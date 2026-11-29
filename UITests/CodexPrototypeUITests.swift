import XCTest

final class CodexPrototypeUITests: XCTestCase {
    @MainActor
    func testAuthoredPluginCanRunOnlyAfterTestingAndEnabling() {
        continueAfterFailure = false
        let app = XCUIApplication()
        app.launchArguments = ["--offline-lab"]
        app.launchEnvironment["CODEX_WORKSHOP_TEST_ID"] = UUID().uuidString
        app.launch()
        let open = app.buttons["open-plugin-workshop"]
        XCTAssertTrue(open.waitForExistence(timeout: 15))
        open.tap()
        let create = app.buttons["create-byte-counter"]
        XCTAssertTrue(create.waitForExistence(timeout: 10))
        create.tap()
        let build = app.buttons["test-authored-plugin"]
        let enable = app.buttons["enable-authored-plugin"]
        let status = app.staticTexts["plugin-workshop-status"]

        reveal(build, in: app)
        XCTAssertFalse(enable.exists)
        build.tap()
        let cancel = app.buttons["取消"]
        XCTAssertTrue(cancel.waitForExistence(timeout: 10))
        cancel.tap()
        XCTAssertTrue(status.waitForExistence(timeout: 10))
        let cancelled = XCTNSPredicateExpectation(predicate: NSPredicate(format: "label == %@", "已取消"),
                                                   object: status)
        XCTAssertEqual(XCTWaiter.wait(for: [cancelled], timeout: 30), .completed)
        XCTAssertFalse(enable.exists)

        build.tap()
        let tested = XCTNSPredicateExpectation(predicate: NSPredicate(format: "label == %@", "测试通过，等待审阅"),
                                                object: status)
        XCTAssertEqual(XCTWaiter.wait(for: [tested], timeout: 120), .completed)
        reveal(enable, in: app)
        XCTAssertTrue(app.staticTexts["plugin-artifact-hash"].exists)
        let screenshot = XCTAttachment(screenshot: XCUIScreen.main.screenshot())
        screenshot.name = "Plugin artifact review"
        screenshot.lifetime = .keepAlways
        add(screenshot)
        enable.tap()
        app.terminate()
        app.launch()
        XCTAssertTrue(open.waitForExistence(timeout: 15))
        open.tap()

        let run = app.buttons["运行 5 字节测试文件"]
        reveal(run, in: app)
        run.tap()
        let allow = app.buttons["允许一次"]
        XCTAssertTrue(allow.waitForExistence(timeout: 8))
        allow.tap()
        let result = XCTNSPredicateExpectation(predicate: NSPredicate(format: "label == %@", "结果：5 字节 · 读取 1 次"),
                                                 object: app.staticTexts["plugin-run-result"])
        XCTAssertEqual(XCTWaiter.wait(for: [result], timeout: 20), .completed)

        let source = app.textViews["plugin-source"]
        for _ in 0..<4 where !source.isHittable { app.swipeDown() }
        XCTAssertTrue(source.isHittable)
        source.tap()
        source.typeText(" ")
        XCTAssertFalse(run.exists)
        XCTAssertFalse(enable.exists)
    }

    @MainActor
    private func reveal(_ element: XCUIElement, in app: XCUIApplication) {
        for _ in 0..<5 where !element.isHittable { app.swipeUp() }
        XCTAssertTrue(element.isHittable)
    }

    @MainActor
    func testCancelButtonAndRestartWithoutRelaunch() {
        continueAfterFailure = false
        let app = XCUIApplication()
        app.launchArguments = ["--offline-lab"]
        app.launch()
        let build = app.buttons["构建并测试"]
        let cancel = app.buttons["取消"]
        let stage = app.staticTexts["build-stage"]

        XCTAssertTrue(build.waitForExistence(timeout: 10))
        XCTAssertFalse(cancel.isEnabled)
        build.tap()
        // The first synthetic tap can focus the freshly launched simulator window.
        if stage.label == "就绪" {
            build.tap()
        }
        XCTAssertTrue(cancel.isEnabled)
        XCTAssertFalse(build.isEnabled)
        cancel.tap()

        let cancelled = NSPredicate(format: "label == %@", "CANCELLED")
        let stopped = XCTNSPredicateExpectation(predicate: cancelled, object: stage)
        XCTAssertEqual(XCTWaiter.wait(for: [stopped], timeout: 20), .completed)
        XCTAssertTrue(build.isEnabled)
        XCTAssertFalse(cancel.isEnabled)

        build.tap()
        let passed = NSPredicate(format: "label == %@", "PASS")
        let finished = XCTNSPredicateExpectation(predicate: passed, object: stage)
        XCTAssertEqual(XCTWaiter.wait(for: [finished], timeout: 90), .completed)
        XCTAssertTrue(build.isEnabled)
        XCTAssertFalse(cancel.isEnabled)
    }
}
