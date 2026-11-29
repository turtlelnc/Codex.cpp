import XCTest

final class CodexLocalAgentUITests: XCTestCase {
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
        XCTAssertTrue(app.buttons["打开 .zip"].waitForExistence(timeout: 10))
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

        let name = app.textFields["local-provider-name"]
        XCTAssertTrue(name.waitForExistence(timeout: 10), app.debugDescription)
        name.tap()
        name.typeText("Fixture")
        let base = app.textFields["local-provider-base"]
        base.tap()
        base.typeText("http://127.0.0.1:18879")
        let models = app.textFields["local-provider-models"]
        models.tap()
        models.typeText("fixture-chat")
        app.swipeUp()
        let key = app.descendants(matching: .any).matching(identifier: "local-provider-key").firstMatch
        XCTAssertTrue(key.waitForExistence(timeout: 10), app.debugDescription)
        key.tap()
        key.typeText("local-fixture-key")
        app.swipeUp()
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
        draft.typeText("Create hello.cpp, build it, and run it.")
        app.buttons["Send"].tap()

        for _ in 0..<4 {
            let allow = app.buttons["Allow once"]
            XCTAssertTrue(allow.waitForExistence(timeout: 90), app.debugDescription)
            allow.tap()
        }
        XCTAssertTrue(app.staticTexts["Verified: local C++ build and execution."].waitForExistence(timeout: 75),
                      app.debugDescription)
        let screenshot = XCTAttachment(screenshot: XCUIScreen.main.screenshot())
        screenshot.name = "Local Agent compiled and ran C++"
        screenshot.lifetime = .keepAlways
        add(screenshot)
    }
}
