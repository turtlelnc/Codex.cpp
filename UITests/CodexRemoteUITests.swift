import XCTest

final class CodexRemoteUITests: XCTestCase {
    @MainActor
    func testIndependentProjectNoticeOnFreshInstall() {
        let app = XCUIApplication()
        app.launchArguments = ["--reset-project-notice"]
        app.launch()
        let acknowledgment = app.buttons["acknowledge-project-notice"]
        XCTAssertTrue(acknowledgment.waitForExistence(timeout: 15))
        XCTAssertTrue(app.staticTexts.containing(NSPredicate(format: "label CONTAINS %@", "Anthropic or OpenAI")).firstMatch.exists)
        acknowledgment.tap()
        let workspaces = app.staticTexts["Your workspaces"]
        if !workspaces.waitForExistence(timeout: 4), acknowledgment.exists { acknowledgment.tap() }
        XCTAssertTrue(workspaces.waitForExistence(timeout: 10))
        XCTAssertTrue(app.staticTexts["Codex.cpp"].exists)
        app.terminate()
        app.launchArguments = []
        app.launch()
        XCTAssertTrue(workspaces.waitForExistence(timeout: 15))
        XCTAssertFalse(acknowledgment.exists)
    }

    @MainActor
    func testWorkspaceFilesPluginCanRestoreBuiltInBrowser() throws {
        let app = try signIn(project: "alpha", credentials: [
            "address": "http://127.0.0.1:18873", "username": "fixture", "token": "fixture-token"
        ], testingFilesPlugin: true)
        app.buttons["project-alpha"].coordinate(withNormalizedOffset: CGVector(dx: 0.26, dy: 0.5)).tap()
        let actions = app.buttons["Workspace actions"]
        XCTAssertTrue(actions.waitForExistence(timeout: 15))
        actions.tap()
        app.buttons["Browse files"].tap()

        let restore = app.buttons["restore-workspace-files"]
        XCTAssertTrue(restore.waitForExistence(timeout: 15))
        XCTAssertTrue(app.buttons["选择文件"].exists)
        XCTAssertFalse(app.textFields["Find a file"].exists)
        restore.tap()
        XCTAssertTrue(app.textFields["Find a file"].waitForExistence(timeout: 15))
        XCTAssertFalse(restore.exists)
        app.buttons["Changes"].tap()
        app.buttons["Files"].tap()
        XCTAssertTrue(app.textFields["Find a file"].waitForExistence(timeout: 10))
    }

    @MainActor
    func testRemoteComposerListsAvailablePluginAndAttachesIt() throws {
        let app = try signIn(project: "alpha", credentials: [
            "address": "http://127.0.0.1:18873", "username": "fixture", "token": "fixture-token"
        ])
        app.buttons["project-alpha"].coordinate(withNormalizedOffset: CGVector(dx: 0.26, dy: 0.5)).tap()
        let input = app.descendants(matching: .any).matching(identifier: "task-draft").firstMatch
        XCTAssertTrue(input.waitForExistence(timeout: 15))
        input.tap()
        input.typeText("@fix")
        let plugin = app.buttons["composer-choice-@fixture-notes"]
        XCTAssertTrue(plugin.waitForExistence(timeout: 10))
        plugin.tap()
        XCTAssertEqual(input.value as? String, "@fixture-notes ")
        XCTAssertEqual(app.staticTexts["selected-plugin"].label, "@fixture-notes")
    }

    @MainActor
    func testDeviceLoginCancellationAndPluginDraft() throws {
        let app = try signIn(project: "alpha", credentials: [
            "address": "http://127.0.0.1:18873", "username": "fixture", "token": "fixture-token"
        ])
        let alpha = app.buttons["project-alpha"]
        alpha.coordinate(withNormalizedOffset: CGVector(dx: 0.26, dy: 0.5)).tap()
        let actions = app.buttons["Workspace actions"]
        XCTAssertTrue(actions.waitForExistence(timeout: 15))
        actions.tap()
        app.buttons["Plugins"].tap()
        let plugin = app.buttons["plugin-fixture-notes"]
        XCTAssertTrue(plugin.waitForExistence(timeout: 10))
        plugin.tap()
        let selected = app.staticTexts["selected-plugin"]
        XCTAssertTrue(selected.waitForExistence(timeout: 10))
        XCTAssertEqual(selected.label, "@fixture-notes")
        app.buttons["Remove plugin"].tap()
        XCTAssertFalse(selected.exists)
        actions.tap()
        app.buttons["Model & permissions"].tap()
        let signIn = app.buttons["登录 ChatGPT"]
        XCTAssertTrue(signIn.waitForExistence(timeout: 10))
        signIn.tap()
        app.buttons["获取设备码"].tap()
        let code = app.staticTexts["FIXT-1234"]
        XCTAssertTrue(code.waitForExistence(timeout: 15))
        app.buttons["取消登录"].tap()
        XCTAssertTrue(app.staticTexts["登录已取消"].waitForExistence(timeout: 15))
        XCTAssertFalse(code.exists)
    }

    @MainActor
    func testHostedAgentFlow() throws {
        let app = try signIn(project: "sim-ui")
        let project = app.buttons["project-sim-ui"]
        capture("01-projects")
        let settings = app.buttons["project-settings"]
        project.coordinate(withNormalizedOffset: CGVector(dx: 0.26, dy: 0.5)).tap()
        if !settings.waitForExistence(timeout: 6), project.exists && project.isHittable {
            project.coordinate(withNormalizedOffset: CGVector(dx: 0.26, dy: 0.5)).tap()
        }
        XCTAssertTrue(settings.waitForExistence(timeout: 20))
        XCTAssertFalse(app.buttons["New session"].exists)
        capture("02-sessions")
        settings.tap()
        XCTAssertTrue(app.staticTexts["Choose model"].waitForExistence(timeout: 12))
        XCTAssertFalse(app.staticTexts["Reasoning effort"].exists)
        capture("11-model-picker")
        app.buttons["Close model picker"].tap()
        app.buttons["reasoning-settings"].tap()
        XCTAssertTrue(app.staticTexts["Reasoning effort"].waitForExistence(timeout: 12))
        XCTAssertFalse(app.staticTexts["Choose model"].exists)
        capture("07-reasoning")
        app.buttons["Close"].tap()

        let field = app.textFields["task-draft"].firstMatch
        let draft = app.textViews["task-draft"].firstMatch
        let allow = app.buttons["approve-operation"]
        let pending = app.staticTexts["pending-job"]

        func send(_ text: String) {
            let input = draft.exists ? draft : field
            XCTAssertTrue(input.waitForExistence(timeout: 12))
            input.tap()
            input.typeText(text)
            app.buttons["send-task"].tap()
        }

        XCUIDevice.shared.orientation = .portrait
        defer { XCUIDevice.shared.orientation = .landscapeLeft }
        send("Create a note. " + String(repeating: "This sentence verifies long messages wrap in portrait. ", count: 4))
        XCTAssertTrue(allow.waitForExistence(timeout: 20))
        capture("04-portrait-approval")
        XCUIDevice.shared.orientation = .landscapeLeft
        XCTAssertTrue(allow.waitForExistence(timeout: 10))
        XCTAssertTrue(pending.waitForExistence(timeout: 8))
        let id = pending.value as? String
        XCTAssertFalse(id?.isEmpty ?? true)
        XCUIDevice.shared.press(.home)
        app.activate()
        XCTAssertTrue(allow.waitForExistence(timeout: 15))
        XCTAssertEqual(pending.value as? String, id)
        capture("04-approval")
        allow.tap()
        waitUntilIdle(app)

        let review = app.buttons["Review changes"].firstMatch
        XCTAssertTrue(review.waitForExistence(timeout: 15))
        review.tap()
        XCTAssertTrue(app.staticTexts["Untracked files"].waitForExistence(timeout: 12))
        app.buttons["Back to conversation"].tap()
        app.buttons["workspace-inspector"].tap()
        let note = app.buttons["file-note.txt"]
        XCTAssertTrue(note.waitForExistence(timeout: 12))
        capture("05-files")
        note.tap()
        XCTAssertTrue(app.textViews["workspace-source-editor"].waitForExistence(timeout: 12))
        capture("09-editor")
        app.buttons["Back"].firstMatch.tap()
        app.buttons["Changes"].tap()
        XCTAssertTrue(app.staticTexts["Untracked files"].waitForExistence(timeout: 12))
        capture("06-changes")
        app.buttons["Terminal"].tap()
        XCTAssertTrue(app.staticTexts["Tool output · Read only"].waitForExistence(timeout: 12))
        capture("10-terminal")
        app.buttons["Back to conversation"].tap()

        send("DENY")
        XCTAssertTrue(allow.waitForExistence(timeout: 20))
        app.buttons["Deny"].tap()
        waitUntilIdle(app)

        send("STOP")
        XCTAssertTrue(allow.waitForExistence(timeout: 20))
        app.buttons["stop-job-menu"].tap()
        app.alerts.buttons["Stop task"].tap()
        waitUntilIdle(app)
    }

    @MainActor
    func testNewSessionEntry() throws {
        let app = try signIn(project: "ipad-demo")
        func open(_ project: String) {
            let row = app.buttons["project-\(project)"]
            row.coordinate(withNormalizedOffset: CGVector(dx: 0.26, dy: 0.5)).tap()
            let title = app.staticTexts["What shall we build?"]
            if !title.waitForExistence(timeout: 6), row.isHittable {
                row.coordinate(withNormalizedOffset: CGVector(dx: 0.26, dy: 0.5)).tap()
            }
            XCTAssertTrue(title.waitForExistence(timeout: 15))
        }

        open("ipad-demo")
        XCTAssertFalse(app.buttons["New session"].exists)
        capture("13-empty-session-ipad")

        app.buttons["project-settings"].tap()
        XCTAssertTrue(app.staticTexts["Choose model"].waitForExistence(timeout: 12))
        XCTAssertFalse(app.staticTexts["Reasoning effort"].exists)
        XCTAssertGreaterThan(app.staticTexts["Choose model"].frame.minY, app.frame.minY + 100)
        capture("11-model-picker-sheet-ipad")
        app.buttons["Close model picker"].tap()
        app.buttons["reasoning-settings"].tap()
        XCTAssertTrue(app.staticTexts["Reasoning effort"].waitForExistence(timeout: 12))
        XCTAssertFalse(app.staticTexts["Choose model"].exists)
        app.buttons["High"].tap()
        capture("07-reasoning-ipad")
        app.buttons["Close"].tap()
        if !app.buttons["project-sim-ui"].isHittable {
            app.buttons["Projects and sessions"].tap()
        }
        open("sim-ui")
        XCTAssertTrue(app.buttons["New session"].waitForExistence(timeout: 15))
        capture("14-existing-session-ipad")
    }

    @MainActor
    private func signIn(project name: String, credentials: [String: String]? = nil,
                        testingFilesPlugin: Bool = false) throws -> XCUIApplication {
        let credentialPath = ProcessInfo.processInfo.environment["CODEX_TEST_CONNECTION"] ??
            "/tmp/codex-ios-simulator-connection.json"
        let values = try credentials ?? JSONDecoder().decode(
            [String: String].self, from: Data(contentsOf: URL(fileURLWithPath: credentialPath)))
        continueAfterFailure = false
        let app = XCUIApplication()
        app.launchArguments = ["--integration-form"]
        app.launchEnvironment = [
            "CODEX_TEST_SERVER": values["address"] ?? "",
            "CODEX_TEST_USERNAME": values["username"] ?? "",
            "CODEX_TEST_TOKEN": values["token"] ?? ""
        ]
        if testingFilesPlugin {
            app.launchArguments.append("--test-plugin-files-slot")
            app.launchEnvironment["CODEX_LOCAL_TEST_ID"] = UUID().uuidString
        }
        app.launch()
        let acknowledge = app.buttons["acknowledge-project-notice"]
        if acknowledge.waitForExistence(timeout: 3) {
            XCTAssertTrue(app.staticTexts.containing(NSPredicate(format: "label CONTAINS %@", "Anthropic or OpenAI")).firstMatch.exists)
            acknowledge.tap()
        }
        let connect = app.buttons["connect-server"]
        XCTAssertTrue(connect.waitForExistence(timeout: 15))
        connect.tap()
        let project = app.buttons["project-\(name)"]
        if !project.waitForExistence(timeout: 5), connect.exists && connect.isEnabled { connect.tap() }
        XCTAssertTrue(project.waitForExistence(timeout: 20))
        let dismissed = XCTNSPredicateExpectation(predicate: NSPredicate(format: "exists == false"), object: connect)
        XCTAssertEqual(XCTWaiter.wait(for: [dismissed], timeout: 10), .completed)
        return app
    }

    private func capture(_ name: String) {
        let attachment = XCTAttachment(screenshot: XCUIScreen.main.screenshot())
        attachment.name = name
        attachment.lifetime = .keepAlways
        add(attachment)
    }

    private func waitUntilIdle(_ app: XCUIApplication) {
        let button = app.buttons["send-task"]
        XCTAssertTrue(button.waitForExistence(timeout: 25))
    }
}
