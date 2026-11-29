import Foundation

@main
enum WorkspaceChecks {
    @MainActor
    static func main() async throws {
        let connection = URL(fileURLWithPath: CommandLine.arguments[1])
        let credentials = try JSONDecoder().decode([String: String].self, from: Data(contentsOf: connection))
        let model = RemoteAgentModel(persistenceURL: connection.deletingLastPathComponent()
            .appendingPathComponent("workspace-app-state-\(UUID()).json"))
        guard let address = credentials["address"], let username = credentials["username"],
              let token = credentials["token"],
              await model.connect(address: address, username: username, token: token, remember: false) else {
            throw Failure.login
        }
        let project = "workspace-" + UUID().uuidString.prefix(8).lowercased()
        try await model.createProject(project)
        guard model.project == project, model.snapshot?.session == "", model.ownsProject else {
            throw Failure.create
        }
        do {
            try await model.changeProjectSetting("provider_save", project: project, fields: [
                "name": .string("must not send"), "key": .string("disposable-test-string")
            ])
            throw Failure.insecure
        } catch let error as TeamError {
            guard error.localizedDescription.contains("HTTPS") else { throw error }
        }
        try await model.changeProjectSetting("provider_save", project: project, fields: [
            "name": .string("Local model"), "base_url": .string("http://127.0.0.1:9999"),
            "api": .string("responses"), "models": .string("fixture-a,fixture-b"), "key": .string("")
        ])
        let catalog = try await model.projectSettings(project)
        guard let provider = catalog["providers"].items.first(where: { $0["name"].string == "Local model" }),
              let id = provider["id"].string else { throw Failure.provider }
        try await model.changeProjectSetting("provider_use", project: project, fields: ["id": .string(id)])
        try await model.changeProjectSetting("model", project: project, fields: ["model": .string("fixture-b")])
        try await model.changeProjectSetting("permission", project: project, fields: ["permission": .string("readonly")])
        guard model.snapshot?.model == "fixture-b", model.snapshot?.permission == "readonly" else {
            FileHandle.standardError.write(Data("observed model=\(model.snapshot?.model ?? "nil") permission=\(model.snapshot?.permission ?? "nil") notice=\(model.message ?? "none")\n".utf8))
            throw Failure.settings
        }
        await model.disconnect()
        print("PASS native client created and opened a project, protected API keys over HTTP, registered and selected a provider/model, and changed permission")
    }

    enum Failure: Error { case login, create, insecure, provider, settings }
}
