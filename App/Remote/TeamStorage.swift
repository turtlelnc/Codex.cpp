import Foundation
import Security

enum TeamKeychain {
    static func token(for endpoint: TeamEndpoint) throws -> String? {
        var query = query(for: endpoint)
        query[kSecReturnData as String] = true
        query[kSecMatchLimit as String] = kSecMatchLimitOne
        var result: CFTypeRef?
        let status = SecItemCopyMatching(query as CFDictionary, &result)
        if status == errSecItemNotFound { return nil }
        try validate(status)
        return (result as? Data).map { String(decoding: $0, as: UTF8.self) }
    }

    static func save(_ token: String, for endpoint: TeamEndpoint) throws {
        let query = query(for: endpoint)
        let data = Data(token.utf8)
        let update = [kSecValueData as String: data]
        let status = SecItemUpdate(query as CFDictionary, update as CFDictionary)
        if status == errSecItemNotFound {
            var item = query
            item[kSecValueData as String] = data
            item[kSecAttrAccessible as String] = kSecAttrAccessibleWhenUnlockedThisDeviceOnly
            try validate(SecItemAdd(item as CFDictionary, nil))
        } else {
            try validate(status)
        }
    }

    static func clear(_ endpoint: TeamEndpoint) throws {
        let status = SecItemDelete(query(for: endpoint) as CFDictionary)
        if status != errSecItemNotFound { try validate(status) }
    }

    private static func query(for endpoint: TeamEndpoint) -> [String: Any] {
        [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: "local.codex.iosprototype.team",
            kSecAttrAccount as String: endpoint.origin + "|" + endpoint.username
        ]
    }

    private static func validate(_ status: OSStatus) throws {
        if status != errSecSuccess {
            throw NSError(domain: NSOSStatusErrorDomain, code: Int(status))
        }
    }
}

struct DraftKey: Codable, Hashable {
    let endpoint: TeamEndpoint
    let project: String
    let session: String
    var scope: TeamScope? = nil
    var workspaceScope: TeamScope { scope ?? .shared }
}

struct TeamSubmission: Codable, Equatable {
    let key: DraftKey
    let id: String
    let text: String
    var jobID: String?
    var requestedPlugin: String? = nil
}

struct TeamStorage: Codable {
    var servers: [TeamEndpoint] = []
    var drafts: [DraftKey: String] = [:]
    var draftPlugins: [DraftKey: String]? = nil
    var submissions: [TeamSubmission] = []

    static func location() throws -> URL {
        let root = try FileManager.default.url(for: .applicationSupportDirectory, in: .userDomainMask,
                                             appropriateFor: nil, create: true)
        var directory = root.appendingPathComponent("RemoteAgent", isDirectory: true)
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        var policy = URLResourceValues()
        policy.isExcludedFromBackup = true
        try directory.setResourceValues(policy)
        return directory.appendingPathComponent("state.json")
    }

    static func load(from override: URL?) throws -> Self {
        let file = try override ?? location()
        guard FileManager.default.fileExists(atPath: file.path) else { return Self() }
        return try JSONDecoder().decode(Self.self, from: Data(contentsOf: file))
    }

    func save(to override: URL?) throws {
        let data = try JSONEncoder().encode(self)
        try data.write(to: override ?? Self.location(), options: [.atomic, .completeFileProtection])
    }
}
