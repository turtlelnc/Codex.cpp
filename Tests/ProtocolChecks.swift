import Foundation

private struct Login: Decodable {
    let address: String
    let username: String
    let token: String
}

enum CheckError: Error {
    case assertion(String)
}

func check(_ success: Bool, _ message: String) throws {
    guard success else { throw CheckError.assertion(message) }
}

func shouldFail(_ label: String, perform: () async throws -> Void) async throws {
    do {
        try await perform()
    } catch {
        print("PASS \(label): \(error.localizedDescription)")
        return
    }
    throw CheckError.assertion(label)
}

func waitFor(_ label: String, until predicate: () async throws -> Bool) async throws {
    for _ in 0..<100 {
        if try await predicate() { return }
        try await Task.sleep(for: .milliseconds(200))
    }
    throw CheckError.assertion(label)
}

@main
enum ProtocolChecks {
    static func main() async throws {
        if CommandLine.arguments[1] == "hosted" {
            let file = URL(fileURLWithPath: CommandLine.arguments[2])
            let login = try JSONDecoder().decode(Login.self, from: Data(contentsOf: file))
            try await run(login, project: "swift-e2e", mock: false)
        } else if CommandLine.arguments[1] == "tls" {
            let endpoint = try TeamEndpoint(address: "https://127.0.0.1:18765", username: "fixture")
            try await shouldFail("untrusted TLS certificate rejected before authentication") {
                do { _ = try await TeamAPI(endpoint: endpoint).signIn(token: "fixture-token") }
                catch let error as URLError where [.serverCertificateUntrusted, .serverCertificateHasUnknownRoot,
                                                    .secureConnectionFailed].contains(error.code) { throw error }
                catch { return }
            }
        } else {
            let invalid = try TeamEndpoint(address: "http://127.0.0.1:18763", username: "fixture")
            try await shouldFail("unsupported protocol before authentication") {
                _ = try await TeamAPI(endpoint: invalid).signIn(token: "fixture-token")
            }
            let login = Login(address: "http://127.0.0.1:18761", username: "fixture", token: "fixture-token")
            try await run(login, project: "alpha", mock: true)
        }
    }

    private static func run(_ login: Login, project: String, mock: Bool) async throws {
        let endpoint = try TeamEndpoint(address: login.address, username: login.username)
        let api = TeamAPI(endpoint: endpoint)
        try await shouldFail("invalid login") { _ = try await api.signIn(token: "wrong-fixture-token") }
        let capabilities = try await api.signIn(token: login.token)
        try check(capabilities.contains("stop.job.v1"), "job-bound stop advertised")
        let projects = try await api.rpc("projects")
        try check(projects["projects"].items.contains(.string(project)), "accessible project")
        _ = try await api.rpc("session", project: project, fields: ["session_id": .null])
        let start = try await api.rpc("snapshot", project: project)
        try check(start["session_id"] == .null, "new session")
        let first: [String: JSONValue] = ["text": .string(mock ? "drop-response" : "Create note.txt"),
                                          "request_id": .string(UUID().uuidString), "expected_session": .string("")]
        let firstResult: JSONValue
        if mock {
            try await shouldFail("response lost after submit") {
                _ = try await api.rpc("send", project: project, fields: first)
            }
            firstResult = try await api.rpc("send", project: project, fields: first)
            try check(firstResult["duplicate"].bool, "lost response reused original ID")
        } else {
            firstResult = try await api.rpc("send", project: project, fields: first)
            let again = try await api.rpc("send", project: project, fields: first)
            try check(again["duplicate"].bool && again["job"] == firstResult["job"], "real server deduplicates in-flight job")
        }
        print("PASS same request ID yields one job")

        func snapshot(_ client: TeamAPI) async throws -> JSONValue {
            try await client.rpc("snapshot", project: project, fields: ["job_binding": .bool(true)])
        }

        try await waitFor("wait for approval") { try await snapshot(api)["pending"]["call_id"].string != nil }
        let restored = TeamAPI(endpoint: endpoint)
        _ = try await restored.signIn(token: login.token)
        let awaiting = try await snapshot(restored)
        try check(awaiting["active_job"] == firstResult["job"], "reconnect preserved job")
        try check(awaiting["pending"]["arguments"].display.contains("note.txt"), "approval arguments")
        let session = awaiting["session_id"].string ?? ""
        let allow: [String: JSONValue] = ["approval": awaiting["pending"]["call_id"],
                                          "allow": .bool(true), "expected_session": .string(session)]
        _ = try await restored.rpc("approve", project: project, fields: allow)
        try await shouldFail("approval is single use") { _ = try await restored.rpc("approve", project: project, fields: allow) }
        try await waitFor("reply completed") { try await !snapshot(restored)["busy"].bool }
        let final = try await snapshot(restored)
        try check(final["timeline"].display.contains(mock ? "Finished" : "DONE note"), "final reply recovered")
        print("PASS reconnect, pending approval, approval accepted, final reply")

        let second = try await restored.rpc("send", project: project, fields: [
            "text": .string("DENY"), "request_id": .string(UUID().uuidString), "expected_session": .string(session)
        ])
        try await waitFor("wait for denial") { try await snapshot(restored)["pending"]["call_id"].string != nil }
        let deny = try await snapshot(restored)
        try await shouldFail("old job cannot stop successor") {
            _ = try await restored.rpc("stop", project: project, fields: [
                "expected_job": firstResult["job"], "expected_session": .string(session)
            ])
        }
        _ = try await restored.rpc("approve", project: project, fields: [
            "approval": deny["pending"]["call_id"], "allow": .bool(false), "expected_session": .string(session)
        ])
        try await waitFor("deny turn end") { try await !snapshot(restored)["busy"].bool }
        print("PASS rejection")

        let third = try await restored.rpc("send", project: project, fields: [
            "text": .string("STOP"), "request_id": .string(UUID().uuidString), "expected_session": .string(session)
        ])
        try await waitFor("wait to stop") { try await snapshot(restored)["active_job"] == third["job"] }
        _ = try await restored.rpc("stop", project: project, fields: [
            "expected_job": third["job"], "expected_session": .string(session)
        ])
        try await waitFor("stopped job is cancelled") {
            let status = try await restored.rpc("project_status", project: project)
            return status["jobs"].items.contains(where: { $0["id"] == third["job"] && $0["status"].string == "cancelled" })
        }
        try check(second["job"] != third["job"], "distinct user operations have distinct jobs")
        try await restored.signOut()
        print("PASS stop and logout")
    }
}
