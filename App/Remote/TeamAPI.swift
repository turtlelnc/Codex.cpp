import Foundation

enum TeamError: LocalizedError {
    case address, handshake, invalidResponse, readOnly, cancelledSelection, staleApproval
    case rejected(Int, String)

    var errorDescription: String? {
        switch self {
        case .address: return "请输入服务器 HTTPS 根地址。Debug 也支持本地测试地址。"
        case .handshake: return "服务器不支持 Codex.cpp 团队协议 1 或缺少作用域快照。"
        case .invalidResponse: return "服务器响应不完整。"
        case .readOnly: return "服务器未协商写入能力。"
        case .cancelledSelection: return "会话已切换，请重新确认。"
        case .staleApproval: return "这项审批已处理或过期，请查看最新状态。"
        case let .rejected(code, message): return "HTTP \(code) · \(message)"
        }
    }
}

struct TeamEndpoint: Codable, Hashable {
    let origin: String
    let username: String

    init(address: String, username: String) throws {
        guard var parts = URLComponents(string: address.trimmingCharacters(in: .whitespacesAndNewlines)),
              let scheme = parts.scheme?.lowercased(), let host = parts.host?.lowercased(),
              !host.isEmpty, parts.user == nil, parts.password == nil, parts.query == nil,
              parts.fragment == nil, ["", "/"].contains(parts.percentEncodedPath),
              parts.port.map({ 1...65535 ~= $0 }) ?? true else { throw TeamError.address }
        #if DEBUG
        let labels = host.split(separator: ".", omittingEmptySubsequences: false)
        let octets = labels.compactMap { UInt8($0) }
        let privateIP = labels.count == 4 && octets.count == 4 && (octets[0] == 127 || octets[0] == 10 ||
            (octets[0] == 192 && octets[1] == 168) ||
            (octets[0] == 172 && 16...31 ~= octets[1]))
        let allowsHTTP = host == "localhost" || host.hasSuffix(".local") || privateIP
        #else
        let allowsHTTP = false
        #endif
        guard scheme == "https" || (scheme == "http" && allowsHTTP) else { throw TeamError.address }
        parts.scheme = scheme
        parts.host = host
        parts.path = ""
        guard let normalized = parts.url?.absoluteString else { throw TeamError.address }
        origin = normalized
        self.username = username.trimmingCharacters(in: .whitespacesAndNewlines)
    }
}

enum JSONValue: Codable, Equatable {
    case null, bool(Bool), number(Double), string(String), array([Self]), object([String: Self])

    init(from decoder: Decoder) throws {
        let input = try decoder.singleValueContainer()
        if input.decodeNil() { self = .null }
        else if let value = try? input.decode(Bool.self) { self = .bool(value) }
        else if let value = try? input.decode(String.self) { self = .string(value) }
        else if let value = try? input.decode(Double.self) { self = .number(value) }
        else if let value = try? input.decode([Self].self) { self = .array(value) }
        else { self = .object(try input.decode([String: Self].self)) }
    }

    func encode(to encoder: Encoder) throws {
        var output = encoder.singleValueContainer()
        switch self {
        case .null: try output.encodeNil()
        case .bool(let value): try output.encode(value)
        case .number(let value): try output.encode(value)
        case .string(let value): try output.encode(value)
        case .array(let value): try output.encode(value)
        case .object(let value): try output.encode(value)
        }
    }

    subscript(key: String) -> Self {
        if case .object(let fields) = self { return fields[key] ?? .null }
        return .null
    }

    var string: String? { if case .string(let value) = self { return value }; return nil }
    var bool: Bool { self == .bool(true) }
    var items: [Self] { if case .array(let values) = self { return values }; return [] }
    var display: String {
        if let string { return string }
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys, .withoutEscapingSlashes]
        guard let data = try? encoder.encode(self) else { return "" }
        return String(decoding: data, as: UTF8.self)
    }
}

final class DirectRequests: NSObject, URLSessionTaskDelegate, @unchecked Sendable {
    func urlSession(_ session: URLSession, task: URLSessionTask,
                    willPerformHTTPRedirection response: HTTPURLResponse,
                    newRequest request: URLRequest,
                    completionHandler: @escaping (URLRequest?) -> Void) {
        completionHandler(nil)
    }
}

enum TeamScope: String, Codable, CaseIterable {
    case shared, personal
    var title: String { self == .shared ? "Shared workspace" : "Personal workspace" }
}

actor TeamAPI {
    let endpoint: TeamEndpoint
    private let network: URLSession
    private var cookie: String?
    private var csrf: String?
    private var capabilities: Set<String> = []

    init(endpoint: TeamEndpoint, configuration: URLSessionConfiguration = .ephemeral) {
        self.endpoint = endpoint
        configuration.httpShouldSetCookies = false
        configuration.httpCookieStorage = nil
        configuration.urlCredentialStorage = nil
        configuration.urlCache = nil
        configuration.timeoutIntervalForRequest = 10
        configuration.timeoutIntervalForResource = 15
        network = URLSession(configuration: configuration, delegate: DirectRequests(), delegateQueue: nil)
    }

    deinit { network.invalidateAndCancel() }

    func signIn(token: String) async throws -> Set<String> {
        cookie = nil
        csrf = nil
        capabilities = []
        let metadata = try await request("protocol", versioned: false)
        let supported = Set(metadata["capabilities"].items.compactMap(\.string))
        guard metadata["application"].string == "codex-cpp", metadata["mode"].string == "server",
              metadata["protocols"].items.contains(.number(1)),
              supported.isSuperset(of: ["scope-auth.v1", "snapshot.full.v1"]) else {
            throw TeamError.handshake
        }
        let login = try await request("login", body: ["username": .string(endpoint.username),
                                                       "password": .string(token)])
        guard login["ok"].bool, cookie != nil else { throw TeamError.invalidResponse }
        let me = try await request("me")
        guard me["mode"].string == "server", me["username"].string == endpoint.username,
              let binding = me["csrf"].string, !binding.isEmpty else { throw TeamError.invalidResponse }
        csrf = binding
        capabilities = supported
        return supported
    }

    func webSettingsCookie() -> HTTPCookie? {
        guard let cookie, csrf != nil, let url = URL(string: endpoint.origin),
              let host = url.host, let separator = cookie.firstIndex(of: "=") else { return nil }
        var properties: [HTTPCookiePropertyKey: Any] = [
            .name: String(cookie[..<separator]),
            .value: String(cookie[cookie.index(after: separator)...]),
            .domain: host, .path: "/", .originURL: url,
            HTTPCookiePropertyKey("HttpOnly"): "TRUE"
        ]
        if url.scheme == "https" { properties[.secure] = "TRUE" }
        return HTTPCookie(properties: properties)
    }

    func signOut() async throws {
        defer { cookie = nil; csrf = nil; capabilities = [] }
        if cookie != nil && csrf != nil { _ = try await request("logout", body: [:]) }
    }

    func rpc(_ op: String, project: String? = nil, scope: TeamScope = .shared, fields: [String: JSONValue] = [:]) async throws -> JSONValue {
        guard csrf != nil, cookie != nil else { throw TeamError.rejected(401, "请重新登录。") }
        if !["projects", "snapshot", "project_status", "providers", "models", "files", "read", "diff", "tool_log", "plugin_catalog", "preferences"].contains(op) &&
            !capabilities.isSuperset(of: ["approval.bound.v1", "request-id.v1", "team.write.v1"]) {
            throw TeamError.readOnly
        }
        var values = fields
        values["op"] = .string(op)
        if let project { values["project"] = .string(project); values["scope"] = .string(scope.rawValue) }
        let response = try await request("rpc", body: values)
        guard response["result"] != .null else { throw TeamError.invalidResponse }
        return response["result"]
    }

    private func request(_ route: String, body: [String: JSONValue]? = nil,
                         versioned: Bool = true) async throws -> JSONValue {
        guard let url = URL(string: endpoint.origin + "/api/" + route) else { throw TeamError.address }
        var req = URLRequest(url: url)
        req.setValue(endpoint.origin, forHTTPHeaderField: "Origin")
        if versioned { req.setValue("1", forHTTPHeaderField: "X-Codex-Protocol") }
        if let cookie { req.setValue(cookie, forHTTPHeaderField: "Cookie") }
        if let csrf { req.setValue(csrf, forHTTPHeaderField: "X-CSRF-Token") }
        if let body {
            req.httpMethod = "POST"
            req.setValue("application/json", forHTTPHeaderField: "Content-Type")
            req.httpBody = try JSONEncoder().encode(body)
        }
        let (data, raw) = try await network.data(for: req)
        guard let response = raw as? HTTPURLResponse else { throw TeamError.invalidResponse }
        let value = try? JSONDecoder().decode(JSONValue.self, from: data)
        guard response.statusCode == 200 else {
            if [401, 426].contains(response.statusCode) { cookie = nil; csrf = nil }
            throw TeamError.rejected(response.statusCode, value?["error"].string ?? "请求未得到确认。")
        }
        guard let value, case .object = value else { throw TeamError.invalidResponse }
        if route == "login", let header = response.value(forHTTPHeaderField: "Set-Cookie"),
           let pair = header.split(separator: ";", maxSplits: 1).first,
           pair.hasPrefix("codex_session_") || pair.hasPrefix("codex_session=") {
            cookie = String(pair)
        }
        return value
    }
}
