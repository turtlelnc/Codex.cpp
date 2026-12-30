import SwiftUI
import Foundation
import Security
import UIKit

struct CodexCredentials: Codable {
    var access: String
    var refresh: String
    var id: String
    var account: String
    var expires: Int
}

enum CodexAuthError: LocalizedError {
    case notSignedIn, address, invalidResponse, http(Int), timeout, noModels, failed(String)

    var errorDescription: String? {
        switch self {
        case .notSignedIn: return "请先登录 ChatGPT。"
        case .address: return "登录服务地址无效。"
        case .invalidResponse: return "登录服务返回的数据不完整。"
        case let .http(status):
            if status == 401 { return "登录已失效，请重新登录 ChatGPT。" }
            if status == 429 { return "ChatGPT 请求过于频繁，请稍后重试。" }
            return "ChatGPT 请求失败（HTTP \(status)）。"
        case .timeout: return "设备登录等待超时，请重新获取设备码。"
        case .noModels: return "Codex 没有返回可用模型。"
        case let .failed(message): return message
        }
    }
}

enum CodexHTTP {
    static func data(url: URL, method: String, body: Data?, contentType: String?,
                     headers: [String: String], timeout: TimeInterval = 30) async throws -> (Int, Data) {
        var request = URLRequest(url: url)
        request.httpMethod = method
        request.httpBody = body
        if let contentType { request.setValue(contentType, forHTTPHeaderField: "Content-Type") }
        for (key, value) in headers { request.setValue(value, forHTTPHeaderField: key) }
        request.timeoutInterval = timeout
        let configuration = URLSessionConfiguration.ephemeral
        configuration.httpShouldSetCookies = false
        configuration.httpCookieStorage = nil
        configuration.urlCredentialStorage = nil
        configuration.urlCache = nil
        configuration.timeoutIntervalForRequest = timeout
        configuration.timeoutIntervalForResource = timeout + 30
        let session = URLSession(configuration: configuration, delegate: DirectRequests(), delegateQueue: nil)
        defer { session.invalidateAndCancel() }
        let (data, response) = try await session.data(for: request)
        guard let http = response as? HTTPURLResponse else { throw CodexAuthError.invalidResponse }
        return (http.statusCode, data)
    }
}

enum CodexAuthStore {
    private static let service = "local.codex.iosprototype.codex"
    private static let account = "chatgpt"

    private static var query: [String: Any] {
        [kSecClass as String: kSecClassGenericPassword,
         kSecAttrService as String: service,
         kSecAttrAccount as String: account]
    }

    static func load() -> CodexCredentials? {
        var request = query
        request[kSecReturnData as String] = true
        request[kSecMatchLimit as String] = kSecMatchLimitOne
        var result: CFTypeRef?
        guard SecItemCopyMatching(request as CFDictionary, &result) == errSecSuccess,
              let data = result as? Data else { return nil }
        return try? JSONDecoder().decode(CodexCredentials.self, from: data)
    }

    static func save(_ credentials: CodexCredentials) throws {
        let data = try JSONEncoder().encode(credentials)
        let update = [kSecValueData as String: data]
        let status = SecItemUpdate(query as CFDictionary, update as CFDictionary)
        if status == errSecItemNotFound {
            var item = query
            item[kSecValueData as String] = data
            item[kSecAttrAccessible as String] = kSecAttrAccessibleWhenUnlockedThisDeviceOnly
            let added = SecItemAdd(item as CFDictionary, nil)
            guard added == errSecSuccess else {
                throw NSError(domain: NSOSStatusErrorDomain, code: Int(added))
            }
        } else if status != errSecSuccess {
            throw NSError(domain: NSOSStatusErrorDomain, code: Int(status))
        }
    }

    static func clear() throws {
        let status = SecItemDelete(query as CFDictionary)
        if status != errSecSuccess && status != errSecItemNotFound {
            throw NSError(domain: NSOSStatusErrorDomain, code: Int(status))
        }
    }
}

enum CodexAuthAPI {
    static let clientID = "app_EMoamEEZ73f0CkXaXp7hrann"
    static let deviceCodeURL = URL(string: "https://auth.openai.com/api/accounts/deviceauth/usercode")!
    static let deviceTokenURL = URL(string: "https://auth.openai.com/api/accounts/deviceauth/token")!
    static let tokenURL = URL(string: "https://auth.openai.com/oauth/token")!
    static let modelsURL = URL(string: "https://chatgpt.com/backend-api/codex/models?client_version=1.0.0")!
    static let responsesURL = URL(string: "https://chatgpt.com/backend-api/codex/responses")!

    struct Device {
        let id: String
        let code: String
        let interval: Int
    }

    struct Poll {
        let status: Int
        let authCode: String
        let verifier: String
    }

    static func requestDeviceCode() async throws -> Device {
        let body = try JSONSerialization.data(withJSONObject: ["client_id": clientID])
        let (status, data) = try await CodexHTTP.data(url: deviceCodeURL, method: "POST", body: body,
                                                      contentType: "application/json",
                                                      headers: ["Accept": "application/json"])
        guard status == 200,
              let json = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            throw CodexAuthError.http(status)
        }
        let id = json["device_auth_id"] as? String ?? ""
        let code = (json["user_code"] as? String) ?? (json["usercode"] as? String) ?? ""
        guard !id.isEmpty, !code.isEmpty else { throw CodexAuthError.invalidResponse }
        let interval = number(json["interval"]) ?? 5
        return Device(id: id, code: code, interval: max(1, min(30, interval)))
    }

    static func pollDeviceToken(id: String, code: String) async throws -> Poll {
        let body = try JSONSerialization.data(withJSONObject: ["device_auth_id": id, "user_code": code])
        let (status, data) = try await CodexHTTP.data(url: deviceTokenURL, method: "POST", body: body,
                                                      contentType: "application/json",
                                                      headers: ["Accept": "application/json"])
        guard status == 200 else { return Poll(status: status, authCode: "", verifier: "") }
        guard let json = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              let authCode = json["authorization_code"] as? String,
              let verifier = json["code_verifier"] as? String,
              !authCode.isEmpty, !verifier.isEmpty else {
            throw CodexAuthError.invalidResponse
        }
        return Poll(status: 200, authCode: authCode, verifier: verifier)
    }

    static func exchange(authCode: String, verifier: String) async throws -> CodexCredentials {
        let fields = [
            "grant_type": "authorization_code",
            "client_id": clientID,
            "code": authCode,
            "code_verifier": verifier,
            "redirect_uri": "https://auth.openai.com/deviceauth/callback"
        ]
        let body = formBody(fields)
        let (status, data) = try await CodexHTTP.data(url: tokenURL, method: "POST", body: body,
                                                      contentType: "application/x-www-form-urlencoded",
                                                      headers: ["Accept": "application/json"])
        guard status == 200 else { throw CodexAuthError.http(status) }
        return try parseCredentials(data)
    }

    static func refresh(_ credentials: CodexCredentials) async throws -> CodexCredentials {
        let fields = [
            "grant_type": "refresh_token",
            "client_id": clientID,
            "refresh_token": credentials.refresh
        ]
        let body = formBody(fields)
        let (status, data) = try await CodexHTTP.data(url: tokenURL, method: "POST", body: body,
                                                      contentType: "application/x-www-form-urlencoded",
                                                      headers: ["Accept": "application/json"])
        guard status == 200 else { throw CodexAuthError.http(status) }
        var next = try parseCredentials(data, accountFallback: credentials.account)
        if next.refresh.isEmpty { next.refresh = credentials.refresh }
        if next.id.isEmpty { next.id = credentials.id }
        return next
    }

    static func parseCredentials(_ data: Data, accountFallback: String = "") throws -> CodexCredentials {
        guard let json = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              let access = json["access_token"] as? String, !access.isEmpty else {
            throw CodexAuthError.invalidResponse
        }
        let refresh = json["refresh_token"] as? String ?? ""
        let id = json["id_token"] as? String ?? ""
        let parsedAccount = id.isEmpty ? "" : account(fromIDToken: id)
        let account = parsedAccount.isEmpty ? accountFallback : parsedAccount
        let expiresIn = number(json["expires_in"]) ?? 3600
        return CodexCredentials(access: access, refresh: refresh, id: id, account: account,
                                expires: Int(Date().timeIntervalSince1970) + max(60, expiresIn))
    }

    static func account(fromIDToken token: String) -> String {
        let parts = token.split(separator: ".")
        guard parts.count >= 2 else { return "" }
        var payload = String(parts[1]).replacingOccurrences(of: "-", with: "+")
            .replacingOccurrences(of: "_", with: "/")
        while payload.count % 4 != 0 { payload += "=" }
        guard let data = Data(base64Encoded: payload),
              let json = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              let auth = json["https://api.openai.com/auth"] as? [String: Any],
              let account = auth["chatgpt_account_id"] as? String else { return "" }
        return account
    }

    static func codexHeaders(_ credentials: CodexCredentials, accept: String) -> [String: String] {
        var headers = ["Authorization": "Bearer \(credentials.access)", "Accept": accept]
        if !credentials.account.isEmpty { headers["ChatGPT-Account-ID"] = credentials.account }
        return headers
    }

    private static func formBody(_ fields: [String: String]) -> Data {
        fields.map { formEncode($0.key) + "=" + formEncode($0.value) }
            .joined(separator: "&").data(using: .utf8) ?? Data()
    }

    private static func formEncode(_ value: String) -> String {
        var allowed = CharacterSet.alphanumerics
        allowed.insert(charactersIn: "-._~")
        return value.addingPercentEncoding(withAllowedCharacters: allowed) ?? value
    }

    private static func number(_ value: Any?) -> Int? {
        if let number = value as? NSNumber { return number.intValue }
        if let string = value as? String { return Int(string) }
        return nil
    }
}

enum CodexAuth {
    static func isSignedIn() -> Bool { CodexAuthStore.load() != nil }

    static func access() async throws -> CodexCredentials {
        guard var credentials = CodexAuthStore.load() else { throw CodexAuthError.notSignedIn }
        if credentials.expires <= Int(Date().timeIntervalSince1970) + 90 {
            credentials = try await CodexAuthAPI.refresh(credentials)
            try CodexAuthStore.save(credentials)
        }
        return credentials
    }

    static func signOut() throws {
        try CodexAuthStore.clear()
    }
}

enum LocalCodexCatalog {
    static func fetch() async throws -> [String] {
        var credentials = try await CodexAuth.access()
        var (status, data) = try await request(credentials)
        if status == 401 {
            credentials = try await CodexAuthAPI.refresh(credentials)
            try CodexAuthStore.save(credentials)
            (status, data) = try await request(credentials)
        }
        guard status == 200 else { throw CodexAuthError.http(status) }
        guard let json = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              let models = json["models"] as? [[String: Any]] else {
            throw CodexAuthError.invalidResponse
        }
        var seen = Set<String>()
        let ids = models.compactMap { model -> String? in
            guard let slug = model["slug"] as? String, !slug.isEmpty else { return nil }
            if let visibility = model["visibility"] as? String, !visibility.isEmpty, visibility != "list" {
                return nil
            }
            return slug
        }.filter { seen.insert($0).inserted }
        guard !ids.isEmpty else { throw CodexAuthError.noModels }
        return ids
    }

    private static func request(_ credentials: CodexCredentials) async throws -> (Int, Data) {
        try await CodexHTTP.data(url: CodexAuthAPI.modelsURL, method: "GET", body: nil, contentType: nil,
                                 headers: CodexAuthAPI.codexHeaders(credentials, accept: "application/json"))
    }
}

final class LocalCodexClient: LocalModelTransport {
    let model: String

    init(model: String) { self.model = model }

    @MainActor func complete(messages: [[String: Any]], tools: [[String: Any]],
                             onDelta: (String) -> Void, onTool: (Int, String) -> Void) async throws -> AgentCompletion {
        var credentials = try await CodexAuth.access()
        let (instructions, input) = Self.convert(messages)
        let body: [String: Any] = [
            "model": model,
            "instructions": instructions,
            "input": input,
            "tools": Self.convertTools(tools),
            "tool_choice": tools.isEmpty ? "none" : "auto",
            "parallel_tool_calls": false,
            "stream": true,
            "store": false
        ]
        let data = try JSONSerialization.data(withJSONObject: body)
        func makeRequest(_ credentials: CodexCredentials) -> URLRequest {
            var headers = CodexAuthAPI.codexHeaders(credentials, accept: "text/event-stream")
            headers["Content-Type"] = "application/json"
            var request = URLRequest(url: CodexAuthAPI.responsesURL)
            request.httpMethod = "POST"
            request.httpBody = data
            request.timeoutInterval = 1800
            for (key, value) in headers { request.setValue(value, forHTTPHeaderField: key) }
            return request
        }
        let configuration = URLSessionConfiguration.ephemeral
        configuration.httpShouldSetCookies = false
        configuration.timeoutIntervalForRequest = 1800
        configuration.timeoutIntervalForResource = 1830
        let session = URLSession(configuration: configuration, delegate: DirectRequests(), delegateQueue: nil)
        defer { session.invalidateAndCancel() }
        for attempt in 0...1 {
            let (bytes, response) = try await session.bytes(for: makeRequest(credentials))
            guard let http = response as? HTTPURLResponse else { throw CodexAuthError.invalidResponse }
            if http.statusCode == 401, attempt == 0 {
                credentials = try await CodexAuthAPI.refresh(credentials)
                try Task.checkCancellation()
                try CodexAuthStore.save(credentials)
                continue
            }
            guard (200..<300).contains(http.statusCode) else { throw CodexAuthError.http(http.statusCode) }
            return try await Self.parseStream(bytes, onDelta: onDelta, onTool: onTool)
        }
        throw CodexAuthError.http(401)
    }

    private static func convert(_ messages: [[String: Any]]) -> (String, [[String: Any]]) {
        var instructions: [String] = []
        var input: [[String: Any]] = []
        for message in messages {
            let role = message["role"] as? String ?? ""
            switch role {
            case "system":
                if let content = message["content"] as? String, !content.isEmpty {
                    instructions.append(content)
                }
            case "user":
                if let content = message["content"] as? String {
                    input.append(["role": "user", "content": content])
                }
            case "assistant":
                if let content = message["content"] as? String, !content.isEmpty {
                    input.append(["role": "assistant", "content": content])
                }
                if let calls = message["tool_calls"] as? [[String: Any]] {
                    for call in calls {
                        guard let id = call["id"] as? String,
                              let function = call["function"] as? [String: Any],
                              let name = function["name"] as? String,
                              let arguments = function["arguments"] as? String else { continue }
                        input.append(["type": "function_call", "call_id": id,
                                      "name": name, "arguments": arguments])
                    }
                }
            case "tool":
                if let id = message["tool_call_id"] as? String,
                   let content = message["content"] as? String {
                    input.append(["type": "function_call_output", "call_id": id, "output": content])
                }
            default:
                break
            }
        }
        return (instructions.joined(separator: "\n\n"), input)
    }

    private static func convertTools(_ tools: [[String: Any]]) -> [[String: Any]] {
        tools.compactMap { tool in
            let function = tool["function"] as? [String: Any]
            let name = (function?["name"] as? String) ?? (tool["name"] as? String)
            guard let name, !name.isEmpty else { return nil }
            var output: [String: Any] = ["type": "function", "name": name]
            if let description = (function?["description"] as? String) ?? (tool["description"] as? String) {
                output["description"] = description
            }
            if let parameters = function?["parameters"] ?? tool["parameters"] {
                output["parameters"] = parameters
            }
            return output
        }
    }

    private static func parseStream(_ bytes: URLSession.AsyncBytes,
                                    onDelta: (String) -> Void, onTool: (Int, String) -> Void) async throws -> AgentCompletion {
        var done: [Int: [String: Any]] = [:]
        var completed = false
        var responseID = ""
        var streamedText = ""
        for try await line in bytes.lines {
            guard let payload = ModelSSE.payload(line) else { continue }
            if payload == "[DONE]" { break }
            let event = try ModelSSE.object(payload)
            guard let type = event["type"] as? String else { continue }
            if type == "response.output_text.delta", let text = event["delta"] as? String {
                streamedText += text
                onDelta(text)
            }
            if (type == "response.output_item.added" || type == "response.output_item.done"),
               let item = event["item"] as? [String: Any], item["type"] as? String == "function_call",
               let name = item["name"] as? String, !name.isEmpty {
                onTool(number(event["output_index"]) ?? 0, name)
            }
            if type == "response.output_item.done" {
                if let item = event["item"] as? [String: Any] {
                    done[number(event["output_index"]) ?? done.count] = item
                }
            } else if type == "response.completed" {
                completed = true
                if let response = event["response"] as? [String: Any] {
                    responseID = response["id"] as? String ?? ""
                    if let output = response["output"] as? [[String: Any]] {
                        for (index, item) in output.enumerated() { done[index] = item }
                    }
                }
            } else if type == "response.failed" || type == "response.incomplete" || type == "error" {
                throw CodexAuthError.failed("Codex 后端返回了失败响应。")
            }
        }
        guard completed else {
            throw CodexAuthError.failed("Codex 流在 response.completed 之前结束。")
        }
        var text = ""
        var calls: [AgentToolCall] = []
        for key in done.keys.sorted() {
            guard let item = done[key], let type = item["type"] as? String else { continue }
            if type == "function_call", let callID = item["call_id"] as? String,
               let name = item["name"] as? String, let arguments = item["arguments"] as? String {
                calls.append(AgentToolCall(id: callID, name: name, arguments: arguments))
            } else if type == "message", let content = item["content"] as? [[String: Any]] {
                for part in content where part["type"] as? String == "output_text" {
                    text += part["text"] as? String ?? ""
                }
            }
        }
        if text.isEmpty { text = streamedText }
        guard !text.isEmpty || !calls.isEmpty else {
            throw CodexAuthError.failed("Codex 响应不包含文本或工具调用。")
        }
        return AgentCompletion(content: text.isEmpty ? nil : text, toolCalls: calls,
                               httpStatus: 200, requestID: responseID.isEmpty ? nil : responseID)
    }

    private static func number(_ value: Any?) -> Int? {
        if let number = value as? NSNumber { return number.intValue }
        if let string = value as? String { return Int(string) }
        return nil
    }
}

@MainActor
final class CodexLoginModel: ObservableObject {
    @Published private(set) var code: String?
    @Published private(set) var status = "准备登录"
    @Published private(set) var error: String?
    @Published private(set) var busy = false
    @Published private(set) var completed = false
    private var task: Task<Void, Never>?

    func start() {
        guard !busy, !completed else { return }
        busy = true
        error = nil
        status = "正在获取设备码"
        task = Task {
            defer { busy = false }
            do {
                let device = try await CodexAuthAPI.requestDeviceCode()
                code = device.code
                status = "等待你在 OpenAI 页面完成授权"
                let deadline = Date().addingTimeInterval(15 * 60)
                while !Task.isCancelled && Date() < deadline {
                    try await Task.sleep(for: .seconds(device.interval))
                    let poll = try await CodexAuthAPI.pollDeviceToken(id: device.id, code: device.code)
                    if poll.status == 200 {
                        let credentials = try await CodexAuthAPI.exchange(authCode: poll.authCode,
                                                                          verifier: poll.verifier)
                        try CodexAuthStore.save(credentials)
                        status = "已登录"
                        completed = true
                        return
                    }
                    guard poll.status == 403 || poll.status == 404 else {
                        throw CodexAuthError.http(poll.status)
                    }
                }
                if !Task.isCancelled { throw CodexAuthError.timeout }
            } catch is CancellationError {
                status = "已取消"
            } catch {
                self.error = error.localizedDescription
                status = "登录未完成"
            }
        }
    }

    func cancel() {
        task?.cancel()
        task = nil
        busy = false
        if !completed { status = "已取消" }
    }
}

struct LocalCodexLoginView: View {
    @Environment(\.dismiss) private var dismiss
    @StateObject private var model = CodexLoginModel()
    var onSuccess: (() -> Void)? = nil

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    Text("在 OpenAI 网站完成设备授权。登录凭据只保存在此设备的 Keychain，不经过 Codex.cpp 服务器。")
                    if let code = model.code, !model.completed {
                        Text(code).font(.title3.monospaced()).textSelection(.enabled)
                        Button("复制设备码") { UIPasteboard.general.string = code }
                        Link("打开 OpenAI 授权页面", destination: URL(string: "https://auth.openai.com/codex/device")!)
                    }
                    if model.busy {
                        ProgressView(model.status)
                    } else {
                        Text(model.status)
                    }
                    if let error = model.error { Text(error).foregroundStyle(.red) }
                }
                Section {
                    if model.completed {
                        Button("完成") { onSuccess?(); dismiss() }
                    } else if model.busy {
                        Button("取消登录", role: .destructive) { model.cancel() }
                    } else {
                        Button("获取设备码") { model.start() }
                    }
                }
            }
            .navigationTitle("登录 ChatGPT")
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button("关闭") { model.cancel(); dismiss() }
                }
            }
            .task { if !model.busy && !model.completed { model.start() } }
            .onDisappear { model.cancel() }
            .onChange(of: model.completed) { _, done in
                if done {
                    onSuccess?()
                    dismiss()
                }
            }
        }
    }
}

struct LocalCodexProviderView: View {
    @Environment(\.dismiss) private var dismiss
    @Environment(\.localDefaults) private var defaults
    @AppStorage("localModelID") private var modelID = LocalProvider.defaultModel
    @State private var signedIn = false
    @State private var models: [String] = []
    @State private var showLogin = false
    @State private var busy = false
    @State private var error: String?
    @State private var status = ""

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    LabeledContent("状态", value: signedIn ? "已登录" : "未登录")
                    Button(signedIn ? "重新登录" : "登录 ChatGPT") { showLogin = true }
                    if signedIn {
                        Button("退出登录", role: .destructive) { signOut() }
                    }
                } header: {
                    Text("Codex")
                } footer: {
                    Text("使用 ChatGPT 订阅登录；凭据保存在此设备的 Keychain，不经过 Codex.cpp 服务器。")
                }
                Section("模型") {
                    if models.isEmpty {
                        Text(signedIn ? "获取模型列表以选择模型。" : "登录后获取模型列表。")
                    }
                    ForEach(models, id: \.self) { Text($0) }
                    Button("获取模型列表") { Task { await fetchModels() } }
                        .disabled(!signedIn || busy)
                    if busy { ProgressView() }
                    if let error { Text(error).foregroundStyle(.red) }
                    if !status.isEmpty { Text(status).foregroundStyle(.secondary) }
                }
                Section("关于与数据") {
                    Text("登录令牌只保存在本机 Keychain；模型请求直接发往 ChatGPT 后端。")
                }
            }
            .navigationTitle("Codex 登录")
            .toolbar {
                ToolbarItem(placement: .confirmationAction) {
                    Button("完成") { dismiss() }
                }
            }
            .onAppear(perform: load)
            .sheet(isPresented: $showLogin, onDismiss: {
                load()
                if signedIn && models.isEmpty { Task { await fetchModels() } }
            }) {
                LocalCodexLoginView()
            }
        }
    }

    private func load() {
        signedIn = CodexAuth.isSignedIn()
        let registry = LocalProviderStore.load(defaults)
        models = registry.providers.first { $0.id == "codex" }?.models ?? []
    }

    private func fetchModels() async {
        error = nil
        status = ""
        busy = true
        defer { busy = false }
        do {
            let fetched = try await LocalCodexCatalog.fetch()
            models = fetched
            updateRegistry()
            status = "已获取 \(fetched.count) 个模型"
        } catch { self.error = error.localizedDescription }
    }

    private func updateRegistry() {
        var registry = LocalProviderStore.load(defaults)
        guard let index = registry.providers.firstIndex(where: { $0.id == "codex" }) else { return }
        registry.providers[index].models = models
        try? LocalProviderStore.save(registry, defaults)
        if registry.active == "codex", !models.contains(modelID), let first = models.first {
            modelID = first
        }
    }

    private func signOut() {
        error = nil
        status = ""
        do {
            try CodexAuth.signOut()
            signedIn = false
            models = []
            updateRegistry()
            status = "已退出登录"
        } catch { self.error = error.localizedDescription }
    }
}
