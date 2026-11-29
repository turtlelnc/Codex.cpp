import Foundation

@main
enum InspectorChecks {
    @MainActor
    static func main() async throws {
        let credentials = URL(fileURLWithPath: CommandLine.arguments[1])
        let config = try JSONDecoder().decode([String: String].self, from: Data(contentsOf: credentials))
        guard let address = config["address"], let username = config["username"], let token = config["token"] else {
            throw Failure.fixture
        }
        let model = RemoteAgentModel(persistenceURL: credentials.deletingLastPathComponent()
            .appendingPathComponent("inspector-\(UUID()).json"))
        guard await model.connect(address: address, username: username, token: token, remember: false) else {
            throw Failure.fixture
        }
        let project = "swift-e2e"
        await model.open(project)
        model.setDraft("Create note.txt")
        await model.send()
        try await until(model) { model.snapshot?.approval != nil }
        guard let approval = model.snapshot?.approval else { throw Failure.job }
        await model.approve(approval, allow: true)
        try await until(model) { model.latestJob?.status == "completed" }

        let file: [String: JSONValue] = ["path": .string("note.txt")]
        guard (try await model.inspect("files"))["files"].items.contains(.string("note.txt")) else {
            throw Failure.files
        }
        let read = try await model.inspect("read", fields: file)
        guard read["editable"].bool, read["text"].display.contains("integration fixture") else { throw Failure.files }
        let changes = try await model.inspect("diff")
        guard changes["untracked"].items.contains(.string("note.txt")) else { throw Failure.diff }

        _ = try await model.inspect("write", fields: [
            "path": .string("note.txt"), "base": read["version"], "text": .string("Edited on iOS\n")
        ])
        do {
            _ = try await model.inspect("write", fields: [
                "path": .string("note.txt"), "base": read["version"], "text": .string("Stale\n")
            ])
            throw Failure.conflict
        } catch TeamError.rejected(400, let reason) {
            guard reason.contains("changed") else { throw Failure.conflict }
        }
        guard (try await model.inspect("read", fields: file))["text"].string == "Edited on iOS\n" else {
            throw Failure.conflict
        }

        guard let session = model.snapshot?.session,
              let call = model.snapshot?.rows.last(where: { $0.callID != nil })?.callID else { throw Failure.log }
        let fields: [String: JSONValue] = ["session_id": .string(session), "call_id": .string(call)]
        let tool = try await model.inspect("tool_log", fields: fields)
        guard tool["arguments"].display.contains("note.txt"), tool["output"] != .null else { throw Failure.log }

        model.setDraft("Shared draft")
        await model.open(project, scope: .personal)
        guard model.scope == .personal, model.draft.isEmpty,
              !(try await model.inspect("files"))["files"].items.contains(.string("note.txt")) else {
            throw Failure.scope
        }
        do {
            _ = try await model.inspect("tool_log", fields: fields)
            throw Failure.scope
        } catch TeamError.rejected(400, _) {}
        model.setDraft("Personal draft")
        await model.open(project, scope: .shared)
        guard model.draft == "Shared draft" else { throw Failure.scope }
        await model.open(project, scope: .personal)
        guard model.draft == "Personal draft" else { throw Failure.scope }
        await model.open(project, scope: .shared)
        let review = try await model.inspect("diff")
        let checkpoint = try await model.inspect("checkpoint", fields: [
            "request_id": .string(UUID().uuidString), "message": .string("Track fixture note"),
            "fingerprint": review["fingerprint"]
        ])
        for _ in 0..<100 {
            let status = try await model.inspect("project_status")
            if status["jobs"].items.contains(where: { $0["id"] == checkpoint["job"] && $0["status"].string == "completed" }) {
                let current = try await model.inspect("read", fields: file)
                _ = try await model.inspect("write", fields: [
                    "path": .string("note.txt"), "base": current["version"], "text": .string("Tracked diff\n")
                ])
                let diff = try await model.inspect("diff")
                guard diff["diff"].display.contains("+Tracked diff") else { throw Failure.diff }
                print("PASS file list and read, real edit, stale-write rejection, tracked/untracked diff, full tool log, scoped files/logs/drafts")
                return
            }
            try await Task.sleep(for: .milliseconds(200))
        }
        throw Failure.diff
    }

    @MainActor
    static func until(_ model: RemoteAgentModel, _ ready: () -> Bool) async throws {
        for _ in 0..<100 {
            if ready() { return }
            try await Task.sleep(for: .milliseconds(200))
            await model.refresh()
        }
        throw Failure.job
    }

    enum Failure: Error { case fixture, job, files, diff, conflict, log, scope }
}
