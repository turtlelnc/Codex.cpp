import XCTest

final class CodexLocalAgentUITests: XCTestCase {
    @MainActor
    func testPackPluginAndReviewBeforeEnabling() {
        continueAfterFailure = false
        let app = XCUIApplication()
        app.launchArguments = ["--test-local-agent", "--test-shared-agent", "--test-plugin-proposal"]
        app.launchEnvironment["CODEX_LOCAL_TEST_ID"] = UUID().uuidString
        app.launch()
        let input = app.descendants(matching: .any).matching(identifier: "local-agent-draft").firstMatch
        XCTAssertTrue(input.waitForExistence(timeout: 15))
        input.tap()
        input.typeText("Pack and propose the plugin.")
        app.buttons["Send"].tap()
        let allow = app.buttons["Allow once"]
        XCTAssertTrue(allow.waitForExistence(timeout: 15))
        allow.tap()
        let enable = app.buttons["启用插件"]
        XCTAssertTrue(enable.waitForExistence(timeout: 15))
        enable.tap()
        XCTAssertTrue(app.staticTexts["Pack and enable verified."].waitForExistence(timeout: 15))
    }

    @MainActor
    func testModelPluginProposalRequiresExplicitDecision() {
        continueAfterFailure = false
        let app = XCUIApplication()
        app.launchArguments = ["--test-local-agent", "--test-shared-agent", "--test-plugin-proposal"]
        app.launchEnvironment["CODEX_LOCAL_TEST_ID"] = UUID().uuidString
        app.launch()
        let input = app.descendants(matching: .any).matching(identifier: "local-agent-draft").firstMatch
        XCTAssertTrue(input.waitForExistence(timeout: 15))
        for (prompt, decision) in [("Propose plugin to deny.", "拒绝"), ("Propose plugin to enable.", "启用插件")] {
            input.tap()
            input.typeText(prompt)
            app.buttons["Send"].tap()
            XCTAssertTrue(app.staticTexts["启用插件？"].waitForExistence(timeout: 15))
            app.buttons[decision].tap()
            XCTAssertTrue(app.buttons["Send"].waitForExistence(timeout: 15))
        }
        XCTAssertEqual(app.staticTexts.matching(identifier: "Plugin decision verified.").count, 2)
        input.tap()
        input.typeText("@wasm")
        XCTAssertTrue(app.buttons["composer-choice-@wasm-file-statistics"].waitForExistence(timeout: 10))
    }

    @MainActor
    func testDeepSeekContinuesAfterTwoToolsAndReportsOutputLimit() {
        continueAfterFailure = false
        let app = XCUIApplication()
        app.launchArguments = ["--test-local-agent", "--test-shared-agent", "--test-deepseek-tool-turn"]
        app.launchEnvironment["CODEX_LOCAL_TEST_ID"] = UUID().uuidString
        app.launch()
        let input = app.descendants(matching: .any).matching(identifier: "local-agent-draft").firstMatch
        XCTAssertTrue(input.waitForExistence(timeout: 15))
        for prompt in ["DeepSeek two tools success", "DeepSeek two tools truncate"] {
            input.tap()
            input.typeText(prompt)
            app.buttons["Send"].tap()
            for _ in 0..<2 {
                let allow = app.buttons["Allow once"]
                XCTAssertTrue(allow.waitForExistence(timeout: 15), app.debugDescription)
                allow.tap()
            }
            let expected = prompt.hasSuffix("success") ? "Completed after both tools."
                : "invalid model response: The model reached its output limit before completing the reply."
            XCTAssertTrue(app.staticTexts[expected].waitForExistence(timeout: 15), app.debugDescription)
        }
    }

    @MainActor
    func testWasmInterfacePackageRunsBeforeEnable() {
        let app = XCUIApplication()
        app.launchArguments = ["--test-wasm-interface-package"]
        app.launch()
        let preview = app.buttons["预览并试用 Wasm 文件统计"]
        XCTAssertTrue(preview.waitForExistence(timeout: 15))
        preview.tap()
        let enable = app.buttons["启用插件"]
        XCTAssertTrue(enable.waitForExistence(timeout: 15))
        XCTAssertFalse(enable.isEnabled)
        let rows = app.descendants(matching: .any)
        let lines = rows.matching(identifier: "interface-stat-lines").firstMatch
        XCTAssertFalse(lines.exists)
        app.buttons["授权读取并计算"].tap()
        XCTAssertTrue(lines.waitForExistence(timeout: 15), app.debugDescription)
        XCTAssertEqual(lines.value as? String, "2")
        XCTAssertTrue(enable.isEnabled)
        app.buttons["重新计算"].tap()
        XCTAssertEqual(lines.value as? String, "2")
        enable.tap()
        let remove = app.buttons["移除界面插件"]
        XCTAssertTrue(remove.waitForExistence(timeout: 15))
        XCTAssertTrue(app.buttons["Wasm 文件统计"].exists)
        remove.tap()
        XCTAssertFalse(app.buttons["Wasm 文件统计"].exists)
    }

    @MainActor
    func testLocalComposerShowsCommandsAndInsertsPluginMention() {
        continueAfterFailure = false
        let app = XCUIApplication()
        app.launchArguments = ["--test-local-agent", "--test-shared-agent", "--test-render-view"]
        app.launchEnvironment["CODEX_LOCAL_TEST_ID"] = UUID().uuidString
        app.launch()
        let input = app.descendants(matching: .any).matching(identifier: "local-agent-draft").firstMatch
        XCTAssertTrue(input.waitForExistence(timeout: 15))
        input.tap()
        input.typeText("/")
        XCTAssertTrue(app.buttons["composer-choice-/model"].waitForExistence(timeout: 10))
        app.buttons["composer-choice-/history"].tap()
        XCTAssertTrue(app.buttons["New chat"].waitForExistence(timeout: 10))
        app.buttons["Done"].tap()
        input.tap()
        input.typeText("Use @file")
        let plugin = app.buttons["composer-choice-@file-statistics"]
        XCTAssertTrue(plugin.waitForExistence(timeout: 10))
        plugin.tap()
        XCTAssertEqual(input.value as? String, "Use @file-statistics ")
        input.typeText("please")
        XCTAssertEqual(input.value as? String, "Use @file-statistics please")
    }

    @MainActor
    func testInterfacePluginStatisticsAndRecount() {
        checkInterfacePluginStatistics()
    }

    @MainActor
    func testAPI1InterfacePluginStatisticsAndRecount() {
        checkInterfacePluginStatistics(manifest: """
        {"api":1,"id":"fixture-lines","ui":{"title":"File statistics",
          "action":{"id":"recount","label":"重新计算","operation":"file.statistics"},
          "rows":[{"metric":"bytes","label":"Bytes"},{"metric":"lines","label":"Lines"}]}}
        """)
    }

    @MainActor
    private func checkInterfacePluginStatistics(manifest: String? = nil) {
        let app = XCUIApplication()
        app.launchArguments = ["--test-interface-plugin"]
        if let manifest { app.launchEnvironment["CODEX_TEST_INTERFACE_MANIFEST"] = manifest }
        app.launch()
        let allow = app.buttons["授权读取并计算"]
        XCTAssertTrue(allow.waitForExistence(timeout: 15))
        let bytes = app.descendants(matching: .any).matching(identifier: "interface-stat-bytes").firstMatch
        let lines = app.descendants(matching: .any).matching(identifier: "interface-stat-lines").firstMatch
        XCTAssertFalse(bytes.exists)
        allow.tap()
        XCTAssertTrue(bytes.waitForExistence(timeout: 10))
        XCTAssertEqual(bytes.value as? String, "3")
        XCTAssertEqual(lines.value as? String, "2")
        app.buttons["重新计算"].tap()
        XCTAssertEqual(bytes.value as? String, "3")
        XCTAssertEqual(lines.value as? String, "2")
    }

    @MainActor
    func testModelOpensInstalledInterfacePluginInChat() {
        continueAfterFailure = false
        let app = XCUIApplication()
        app.launchArguments = ["--test-local-agent", "--test-shared-agent", "--test-render-view"]
        app.launchEnvironment["CODEX_LOCAL_TEST_ID"] = UUID().uuidString
        app.launch()
        let draft = app.descendants(matching: .any).matching(identifier: "local-agent-draft").firstMatch
        XCTAssertTrue(draft.waitForExistence(timeout: 15))
        draft.tap()
        draft.typeText("Show the local file statistics panel.")
        app.buttons["Send"].tap()
        XCTAssertTrue(app.staticTexts["The file statistics panel is ready."].waitForExistence(timeout: 15))
        app.buttons["文件统计"].tap()

        let allow = app.buttons["授权读取并计算"]
        let bytes = app.descendants(matching: .any).matching(identifier: "interface-stat-bytes").firstMatch
        XCTAssertTrue(allow.waitForExistence(timeout: 10))
        XCTAssertFalse(bytes.exists)
        allow.tap()
        XCTAssertTrue(bytes.waitForExistence(timeout: 10))
        XCTAssertEqual(bytes.value as? String, "20")
        app.buttons["重新计算"].tap()
        app.buttons["完成"].tap()

        draft.tap()
        draft.typeText("Try an uninstalled interface plugin.")
        app.buttons["Send"].tap()
        XCTAssertTrue(app.staticTexts["Unknown interface plugin rejected."].waitForExistence(timeout: 15))
        XCTAssertEqual(app.buttons.matching(identifier: "文件统计").count, 1)
    }

    @MainActor
    func testChatRendersBundledMathMarkdown() {
        XCUIDevice.shared.orientation = .portrait
        defer { XCUIDevice.shared.orientation = .landscapeLeft }
        let app = XCUIApplication()
        app.launchArguments = ["--test-chat-math"]
        app.launch()
        let web = app.webViews["chat-math-message"]
        XCTAssertTrue(web.waitForExistence(timeout: 15))
        XCTAssertTrue(web.staticTexts["Math layout"].waitForExistence(timeout: 15))
        let copy = web.buttons["复制代码"]
        XCTAssertTrue(copy.waitForExistence(timeout: 10))
        if !copy.isHittable { app.scrollViews.firstMatch.swipeUp() }
        copy.tap()
        let draft = app.descendants(matching: .any).matching(identifier: "math-copy-draft").firstMatch
        XCTAssertTrue(draft.exists)
        draft.press(forDuration: 1)
        let paste = app.menuItems.matching(NSPredicate(format: "label IN %@", ["Paste", "粘贴"])).firstMatch
        XCTAssertTrue(paste.waitForExistence(timeout: 5))
        paste.tap()
        let pasted = XCTNSPredicateExpectation(
            predicate: NSPredicate { _, _ in
                (draft.value as? String)?.trimmingCharacters(in: .newlines) == "int main() {\n    return 0;\n}"
            },
            object: nil
        )
        XCTAssertEqual(XCTWaiter.wait(for: [pasted], timeout: 8), .completed)
        let screenshot = XCTAttachment(screenshot: XCUIScreen.main.screenshot())
        screenshot.name = "Chat layout with formulas"
        screenshot.lifetime = .keepAlways
        add(screenshot)
    }

    @MainActor
    func testSharedAgentFileReadApprovalAndResult() {
        continueAfterFailure = false
        let app = XCUIApplication()
        app.launchArguments = ["--test-local-agent", "--test-shared-agent"]
        app.launchEnvironment["CODEX_LOCAL_TEST_ID"] = UUID().uuidString
        app.launch()
        let draft = app.descendants(matching: .any).matching(identifier: "local-agent-draft").firstMatch
        XCTAssertTrue(draft.waitForExistence(timeout: 15))
        draft.tap()
        draft.typeText("Shared Core iPad read.")
        app.buttons["Send"].tap()
        let allow = app.buttons["Allow once"]
        XCTAssertTrue(allow.waitForExistence(timeout: 20))
        allow.tap()
        XCTAssertTrue(app.staticTexts["Shared read round trip verified."].waitForExistence(timeout: 15))

        draft.tap()
        draft.typeText("Deny reading hello.cpp.")
        app.buttons["Send"].tap()
        let deny = app.buttons["Deny"]
        XCTAssertTrue(deny.waitForExistence(timeout: 15))
        deny.tap()
        XCTAssertTrue(app.staticTexts["Read denial verified."].waitForExistence(timeout: 15))

        draft.tap()
        draft.typeText("Cancel an approved-read prompt.")
        app.buttons["Send"].tap()
        XCTAssertTrue(allow.waitForExistence(timeout: 15))
        app.buttons["Stop"].tap()
        XCTAssertTrue(app.staticTexts["Completed file changes are kept."].waitForExistence(timeout: 15))
        XCTAssertFalse(allow.exists)
        draft.tap()
        draft.typeText("Check the cancelled read.")
        app.buttons["Send"].tap()
        XCTAssertTrue(app.staticTexts["Cancelled read stayed out of tool history."].waitForExistence(timeout: 15))

    }

    @MainActor
    func testLocalPermissionMenuDistinguishesAllModes() {
        let app = XCUIApplication()
        app.launchArguments = ["--test-local-agent"]
        app.launchEnvironment["CODEX_LOCAL_TEST_ID"] = UUID().uuidString
        app.launch()

        let chooser = app.buttons["chat-permissions"]
        XCTAssertTrue(chooser.waitForExistence(timeout: 15))
        XCTAssertEqual(chooser.value as? String, "Workspace write")
        chooser.tap()
        app.buttons["Read only"].tap()
        XCTAssertEqual(chooser.value as? String, "Read only")
        chooser.tap()
        app.buttons["Full Access"].tap()
        let enable = app.buttons["Enable Full Access"]
        XCTAssertTrue(enable.waitForExistence(timeout: 10))
        enable.tap()
        XCTAssertEqual(chooser.value as? String, "Full Access")
    }

    @MainActor
    func testDeleteActiveModelProviderFromList() {
        continueAfterFailure = false
        let app = XCUIApplication()
        app.launchArguments = ["--test-local-agent"]
        app.launchEnvironment["CODEX_LOCAL_TEST_ID"] = UUID().uuidString
        app.launch()
        let settings = app.buttons["local-settings"]
        XCTAssertTrue(settings.waitForExistence(timeout: 15))
        settings.tap()
        app.buttons["local-provider-add"].tap()
        app.buttons["Codex"].tap()
        XCTAssertTrue(app.buttons["登录 ChatGPT"].waitForExistence(timeout: 10) ||
                      app.buttons["重新登录"].exists)
        app.buttons["完成"].firstMatch.tap()
        app.buttons["local-provider-add"].tap()
        app.buttons["API"].tap()
        XCTAssertTrue(app.staticTexts["API 格式"].waitForExistence(timeout: 10))
        let anthropic = app.buttons["Anthropic"]
        XCTAssertTrue(anthropic.waitForExistence(timeout: 10))
        anthropic.tap()
        let formatScreenshot = XCTAttachment(screenshot: XCUIScreen.main.screenshot())
        formatScreenshot.name = "Provider API format"
        formatScreenshot.lifetime = .keepAlways
        add(formatScreenshot)
        for (field, value) in [
            ("local-provider-name", "Disposable"),
            ("local-provider-base", "http://127.0.0.1:18881/v1"),
            ("local-provider-models", "disposable-model")
        ] {
            let input = app.textFields[field]
            XCTAssertTrue(input.waitForExistence(timeout: 10))
            input.tap()
            input.typeText(value)
            XCTAssertEqual(input.value as? String, value)
        }
        let save = app.buttons["local-provider-save"]
        if !save.isHittable { app.swipeUp() }
        save.tap()
        let activate = app.buttons["local-provider-use-Disposable"]
        XCTAssertTrue(activate.waitForExistence(timeout: 10))
        activate.tap()
        XCTAssertFalse(activate.isEnabled)
        let remove = app.buttons["local-provider-delete-Disposable"]
        remove.tap()
        app.alerts.buttons["取消"].tap()
        XCTAssertTrue(remove.exists)
        remove.tap()
        app.alerts.buttons["删除"].tap()
        XCTAssertFalse(remove.exists)
        XCTAssertFalse(app.buttons["local-provider-use-默认模型服务"].isEnabled)
        app.terminate()
        app.launch()
        XCTAssertTrue(settings.waitForExistence(timeout: 15))
        settings.tap()
        XCTAssertTrue(app.buttons["local-provider-add"].waitForExistence(timeout: 10))
        XCTAssertFalse(remove.exists)
        XCTAssertFalse(app.buttons["local-provider-use-默认模型服务"].isEnabled)
    }

    @MainActor
    func testApplicationSettingsOpensPluginOptions() {
        let app = XCUIApplication()
        app.launch()
        let notice = app.buttons["acknowledge-project-notice"]
        if notice.waitForExistence(timeout: 3) { notice.tap() }
        let settings = app.buttons["application-settings"]
        XCTAssertTrue(settings.waitForExistence(timeout: 15))
        let defaultWorkspace = app.buttons["default-workspace"]
        XCTAssertTrue(defaultWorkspace.waitForExistence(timeout: 10))
        defaultWorkspace.tap()
        let title = app.staticTexts["Default workspace"]
        XCTAssertTrue(title.waitForExistence(timeout: 10))
        XCTAssertFalse(app.buttons["Send"].isEnabled)
        app.buttons["Close"].tap()
        XCTAssertTrue(settings.waitForExistence(timeout: 10))
        settings.tap()
        let context = app.buttons["本机模型设置"]
        XCTAssertTrue(context.waitForExistence(timeout: 10))
        context.tap()
        let unlimited = app.switches["local-unlimited-agent-steps"]
        XCTAssertTrue(unlimited.waitForExistence(timeout: 10))
        let original = unlimited.value as? String
        unlimited.coordinate(withNormalizedOffset: CGVector(dx: 0.95, dy: 0.5)).tap()
        XCTAssertNotEqual(unlimited.value as? String, original)
        app.buttons["完成"].firstMatch.tap()
        context.tap()
        XCTAssertTrue(unlimited.waitForExistence(timeout: 10))
        XCTAssertNotEqual(unlimited.value as? String, original)
        unlimited.coordinate(withNormalizedOffset: CGVector(dx: 0.95, dy: 0.5)).tap()
        XCTAssertEqual(unlimited.value as? String, original)
        app.buttons["完成"].firstMatch.tap()
        let plugins = app.buttons["插件管理"]
        XCTAssertTrue(plugins.waitForExistence(timeout: 10))
        plugins.tap()
        XCTAssertTrue(app.buttons["导入插件"].waitForExistence(timeout: 10))
        XCTAssertTrue(app.buttons["使用模型制作"].exists)
        XCTAssertFalse(app.buttons["离线实验台"].exists)
        XCTAssertFalse(app.buttons["打开制作工作台"].exists)
        app.buttons["使用模型制作"].tap()
        let draft = app.descendants(matching: .any).matching(identifier: "local-agent-draft").firstMatch
        XCTAssertTrue(draft.waitForExistence(timeout: 15), app.debugDescription)
        XCTAssertTrue(title.exists)
        XCTAssertEqual(draft.value as? String, "帮我制作一个简单的 C++ 插件，统计选中文件的字节数。")
        XCTAssertTrue(app.buttons["Send"].exists)
        XCTAssertFalse(app.buttons["Stop"].exists)
    }

    @MainActor
    func testLocalAgentEditsBuildsAndRuns() {
        continueAfterFailure = false
        let app = XCUIApplication()
        app.launchArguments = ["--test-local-agent"]
        app.launchEnvironment["CODEX_LOCAL_TEST_ID"] = UUID().uuidString
        app.launch()
        let settings = app.buttons["local-settings"]
        XCTAssertTrue(settings.waitForExistence(timeout: 20), app.debugDescription)
        settings.tap()
        XCTAssertFalse(app.buttons["插件管理"].exists)

        let addButton = app.buttons["local-provider-add"]
        XCTAssertTrue(addButton.waitForExistence(timeout: 10), app.debugDescription)
        addButton.tap()
        app.buttons["API"].tap()

        let name = app.textFields["local-provider-name"]
        XCTAssertTrue(name.waitForExistence(timeout: 10), app.debugDescription)
        name.tap()
        name.typeText("Fixture")
        let base = app.textFields["local-provider-base"]
        base.tap()
        base.typeText("http://127.0.0.1:18881")
        let models = app.textFields["local-provider-models"]
        models.tap()
        models.typeText("fixture-chat")
        let save = app.buttons["local-provider-save"]
        XCTAssertTrue(save.waitForExistence(timeout: 10), app.debugDescription)
        save.tap()

        XCTAssertTrue(app.staticTexts["默认模型服务"].waitForExistence(timeout: 10), app.debugDescription)
        XCTAssertTrue(app.staticTexts["Fixture"].waitForExistence(timeout: 10), app.debugDescription)
        let use = app.buttons["local-provider-use-Fixture"]
        XCTAssertTrue(use.waitForExistence(timeout: 10), app.debugDescription)
        use.tap()
        app.buttons["完成"].tap()

        let model = app.buttons["Model"]
        XCTAssertTrue(model.waitForExistence(timeout: 10), app.debugDescription)
        model.tap()
        let liveModel = app.buttons["local-model-fixture-reasoner"]
        XCTAssertTrue(liveModel.waitForExistence(timeout: 20), app.debugDescription)
        let option = app.buttons["local-model-fixture-chat"]
        XCTAssertTrue(option.waitForExistence(timeout: 10), app.debugDescription)
        option.tap()
        let draft = app.descendants(matching: .any).matching(identifier: "local-agent-draft").firstMatch
        XCTAssertTrue(draft.waitForExistence(timeout: 10))
        draft.tap()
        draft.typeText("Streaming check.")
        app.staticTexts.matching(NSPredicate(format: "label BEGINSWITH %@", "Ask the agent to work")).firstMatch.tap()
        app.buttons["Send"].tap()
        XCTAssertTrue(app.staticTexts["First delta"].waitForExistence(timeout: 4))
        XCTAssertTrue(app.buttons["Stop"].exists)
        XCTAssertTrue(app.staticTexts["First delta and final delta."].waitForExistence(timeout: 15))

        let permissions = app.buttons["chat-permissions"]
        XCTAssertTrue(permissions.waitForExistence(timeout: 10))
        permissions.tap()
        app.buttons["Read only"].tap()
        draft.tap()
        draft.typeText("Read-only check.")
        app.buttons["Send"].tap()
        XCTAssertTrue(app.staticTexts["Read-only verified"].waitForExistence(timeout: 20), app.debugDescription)
        XCTAssertTrue(app.staticTexts["Write blocked"].exists)
        XCTAssertTrue(app.staticTexts["int sample = 42;"].exists)
        XCTAssertFalse(app.buttons["Allow once"].exists)
        let message = app.descendants(matching: .any).matching(identifier: "user-chat-message")
            .containing(.staticText, identifier: "Read-only check.").firstMatch
        XCTAssertTrue(message.exists)
        XCTAssertLessThan(message.frame.width, app.frame.width / 3)
        XCTAssertGreaterThan(message.frame.midX, app.frame.midX)
        let layout = XCTAttachment(screenshot: XCUIScreen.main.screenshot())
        layout.name = "Chat bubble and tool background"
        layout.lifetime = .keepAlways
        add(layout)

        permissions.tap()
        app.buttons["Workspace write"].tap()
        draft.tap()
        draft.typeText("Create hello.cpp, build it, and run it.")
        app.buttons["Send"].tap()

        for _ in 0..<4 {
            let allow = app.buttons["Allow once"]
            XCTAssertTrue(allow.waitForExistence(timeout: 90), app.debugDescription)
            allow.tap()
        }
        XCTAssertTrue(app.staticTexts["Verified: local C++ build and execution."].waitForExistence(timeout: 75),
                      app.debugDescription)
        XCTAssertTrue(app.staticTexts["Changes"].waitForExistence(timeout: 10))
        XCTAssertTrue(app.staticTexts["hello.cpp"].exists)
        permissions.tap()
        app.buttons["Full Access"].tap()
        let enable = app.buttons["Enable Full Access"]
        XCTAssertTrue(enable.waitForExistence(timeout: 10))
        enable.tap()
        draft.tap()
        draft.typeText("Full Access check.")
        app.buttons["Send"].tap()
        XCTAssertTrue(app.staticTexts["Full Access verified."].waitForExistence(timeout: 15))
        XCTAssertFalse(app.buttons["Allow once"].exists)
        let screenshot = XCTAttachment(screenshot: XCUIScreen.main.screenshot())
        screenshot.name = "Local Agent compiled and ran C++"
        screenshot.lifetime = .keepAlways
        add(screenshot)

        app.terminate()
        app.launch()
        let chatHistory = app.buttons["Chat history"]
        XCTAssertTrue(chatHistory.waitForExistence(timeout: 15))
        XCTAssertFalse(app.staticTexts["Full Access verified."].exists)
        chatHistory.tap()
        app.buttons.containing(.staticText, identifier: "Streaming check.").firstMatch.tap()
        XCTAssertTrue(app.staticTexts["Full Access verified."].waitForExistence(timeout: 10))
        XCTAssertEqual(app.buttons["chat-permissions"].value as? String, "Workspace write")
        chatHistory.tap()
        app.buttons["New chat"].tap()
        XCTAssertFalse(app.staticTexts["Full Access verified."].exists)
        chatHistory.tap()
        app.buttons.containing(.staticText, identifier: "Streaming check.").firstMatch.tap()
        XCTAssertTrue(app.staticTexts["Full Access verified."].waitForExistence(timeout: 10))
        draft.tap()
        draft.typeText("Restore context check.")
        app.buttons["Send"].tap()
        XCTAssertTrue(app.staticTexts["Saved context verified."].waitForExistence(timeout: 15))

        draft.tap()
        draft.typeText("Early tool check.")
        app.buttons["Send"].tap()
        XCTAssertTrue(app.staticTexts["Using list_dir"].waitForExistence(timeout: 4))
        XCTAssertFalse(app.buttons["Allow once"].exists)
        XCTAssertTrue(app.buttons["Allow once"].waitForExistence(timeout: 15))
        app.buttons["Allow once"].tap()
        XCTAssertTrue(app.staticTexts["Early tool verified."].waitForExistence(timeout: 10))

        draft.tap()
        draft.typeText("Interrupted formula check.")
        app.buttons["Send"].tap()
        XCTAssertTrue(app.webViews["chat-math-message"].waitForExistence(timeout: 15))
        XCTAssertTrue(app.buttons["Stop"].exists)
        XCTAssertFalse(app.staticTexts["Uninterrupted tail."].exists)
        app.terminate()
        app.launch()
        XCTAssertTrue(chatHistory.waitForExistence(timeout: 15))
        XCTAssertFalse(app.webViews["chat-math-message"].exists)
        chatHistory.tap()
        app.buttons.containing(.staticText, identifier: "Streaming check.").firstMatch.tap()
        XCTAssertTrue(app.webViews["chat-math-message"].waitForExistence(timeout: 15))
        let resume = app.buttons["Continue interrupted reply"]
        XCTAssertTrue(resume.waitForExistence(timeout: 10))
        resume.tap()
        XCTAssertTrue(app.staticTexts["Partial output restored and continued."].waitForExistence(timeout: 15))


    }
}
