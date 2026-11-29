import Foundation

@main
enum ModelChecks {
    @MainActor
    static func main() async throws {
        let directory = URL(fileURLWithPath: CommandLine.arguments[1], isDirectory: true)
        let file = directory.appendingPathComponent("test-state.json")
        let model = RemoteAgentModel(persistenceURL: file)
        guard await model.connect(address: "http://127.0.0.1:18761", username: "fixture",
                                  token: "fixture-token", remember: false) else { throw Failure.login }

        let slow = Task { await model.open("alpha") }
        try await Task.sleep(for: .milliseconds(50))
        await model.open("beta")
        await slow.value
        guard model.project == "beta", model.snapshot?.session == "b" else { throw Failure.project }

        model.setDraft("beta-only draft")
        model.selectPlugin("fixture-notes")
        model.select(session: "a")
        try await Task.sleep(for: .milliseconds(20))
        model.select(session: "b")
        for _ in 0..<80 where model.selecting {
            try await Task.sleep(for: .milliseconds(25))
        }
        guard model.snapshot?.session == "b", model.draft == "beta-only draft",
              model.draftPlugin == "fixture-notes" else { throw Failure.session }

        model.setDraft("drop-response")
        await model.send()
        guard let pending = model.pending, pending.requestedPlugin == "fixture-notes",
              model.draft == "drop-response" else { throw Failure.uncertain }
        await model.disconnect()

        let reopened = RemoteAgentModel(persistenceURL: file)
        guard await reopened.connect(address: "http://127.0.0.1:18761", username: "fixture",
                                     token: "fixture-token", remember: false) else { throw Failure.login }
        await reopened.open("beta")
        guard reopened.pending?.id == pending.id, reopened.draftPlugin == "fixture-notes" else { throw Failure.uncertain }
        await reopened.send()
        guard reopened.pending == nil, let original = reopened.latestJob,
              reopened.draftPlugin == nil, original.requestedPlugin == "fixture-notes",
              reopened.jobs.count == 1, let approval = reopened.snapshot?.approval else { throw Failure.duplicate }
        await reopened.approve(approval, allow: false)
        guard reopened.latestJob?.id == original.id, reopened.latestJob?.status == "completed",
              reopened.snapshot?.approval == nil else { throw Failure.denial }
        guard try String(contentsOf: file, encoding: .utf8).contains("fixture-token") == false else {
            throw Failure.secret
        }
        await reopened.open("alpha")
        reopened.setDraft("Keep this text")
        reopened.selectPlugin("missing-plugin")
        await reopened.send()
        guard reopened.pending == nil, reopened.draft == "Keep this text",
              reopened.draftPlugin == "missing-plugin",
              reopened.pluginSelectionError?.contains("unavailable") == true else { throw Failure.plugin }
        reopened.selectPlugin(nil)
        guard reopened.draft == "Keep this text", reopened.pluginSelectionError == nil else {
            throw Failure.plugin
        }
        let receipt = TeamJob(.object([
            "id": .string("job-receipt"), "op": .string("send"), "scope": .string("shared"),
            "status": .string("completed"), "requested_plugin": .string("fixture-notes"),
            "result": .object([
                "plugin_session_id": .string("new-session"),
                "plugin_call": .object([
                    "plugin": .string("fixture-notes"), "session_id": .string("new-session"),
                    "call_id": .string("call-1"), "exit_code": .number(0)
                ])
            ])
        ]), scope: .shared)
        guard receipt?.pluginSession == "new-session", receipt?.pluginCall?.id == "call-1",
              receipt?.pluginCall?.exitCode == 0 else { throw Failure.plugin }
        let originalPreferences = try await reopened.inspect("preferences")
        let updated = try await reopened.inspect("preferences_save", fields: [
            "side_chat": .bool(false), "auto_suggestions": .bool(true),
            "carry_reasoning": .bool(true), "max_steps": .string("24")
        ])
        let reloaded = try await reopened.inspect("preferences")
        guard originalPreferences["side_chat"].bool, updated == reloaded,
              !reloaded["side_chat"].bool, reloaded["auto_suggestions"].bool,
              reloaded["carry_reasoning"].bool, reloaded["max_steps"].string == "24" else {
            throw Failure.preferences
        }
        _ = try await reopened.inspect("preferences_save", fields: ["max_steps": .string("unlimited")])
        let unlimited = try await reopened.inspect("preferences")
        guard unlimited["max_steps"].string == "unlimited" else { throw Failure.preferences }
        await reopened.open("beta")
        let otherWorkspace = try await reopened.inspect("preferences")
        guard otherWorkspace == originalPreferences else { throw Failure.preferences }
        print("PASS persisted preferences and workspace isolation")
        print("PASS durable plugin selection, identical retry payload and unavailable-plugin draft recovery")
        print("PASS delayed project response, rapid session switch, scoped draft, durable outbox, reconnect, resubmit once, denial, no stored token")
    }

    enum Failure: Error { case login, project, session, uncertain, duplicate, denial, secret, plugin, preferences }
}
