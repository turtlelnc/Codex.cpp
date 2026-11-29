import SwiftUI
import WebKit

struct ApplicationSettingsView: View {
    @Environment(\.dismiss) private var dismiss
    @ObservedObject var model: RemoteAgentModel
    let createPlugin: () -> Void
    @State private var localSettings: LocalAgentSettingsView.SectionFocus?

    var body: some View {
        NavigationStack {
            Form {
                Section("常规") {
                    if model.project != nil {
                        NavigationLink("对话辅助") { WorkspacePreferencesView(model: model, context: false) }
                    } else {
                        Text("选择远程工作区后可管理对话辅助。").foregroundStyle(.secondary)
                    }
                }
                Section("模型与上下文") {
                    Button("本机模型设置") { localSettings = .context }
                    if model.project != nil {
                        NavigationLink("工作区模型与上下文") { WorkspacePreferencesView(model: model, context: true) }
                    }
                }
                Section("模型提供商") {
                    Button("本机模型提供商") { localSettings = .providers }
                    webLink("服务器模型提供商", tab: "providers")
                }
                if model.connected {
                    Section("团队") {
                        webLink("团队管理", tab: "team")
                        Button("退出服务器", role: .destructive) { Task { await model.disconnect() } }
                    }
                }
                Section("插件") {
                    NavigationLink("插件管理") {
                        PluginSettingsView(serverServices: webDestination(tab: "plugins"), createWithModel: createPlugin)
                    }
                }
                Section("关于与数据") {
                    Text("Codex.cpp · 独立项目")
                    Text("远程工作区的数据保存在服务器。本机插件和本机模型设置保存在此设备。")
                        .foregroundStyle(.secondary)
                    webLink("服务器关于与数据", tab: "about")
                }
            }
            .navigationTitle("设置")
            .toolbar { Button("完成") { dismiss() } }
            .sheet(item: $localSettings) { LocalAgentSettingsView(focus: $0) }
        }
    }

    private func webDestination(tab: String) -> ConnectedWebSettings? {
        guard model.connected, let endpoint = model.endpoint, let origin = URL(string: endpoint.origin) else {
            return nil
        }
        return ConnectedWebSettings(model: model, origin: origin, project: model.project,
                                    scope: model.scope, tab: tab)
    }

    @ViewBuilder private func webLink(_ title: String, tab: String) -> some View {
        if let destination = webDestination(tab: tab) {
            NavigationLink(title) { destination }
        }
    }
}


struct ConnectedWebSettings: View {
    @ObservedObject var model: RemoteAgentModel
    let origin: URL
    let project: String?
    let scope: TeamScope
    let tab: String
    @State private var cookie: HTTPCookie?
    @State private var ready = false

    var body: some View {
        Group {
            if let cookie {
                ConnectionSettingsWebView(origin: origin, cookie: cookie, project: project, scope: scope, tab: tab)
            } else if ready {
                ContentUnavailableView("请重新连接服务器", systemImage: "network.slash")
            } else {
                ProgressView()
            }
        }
        .navigationTitle("服务器设置")
        .navigationBarTitleDisplayMode(.inline)
        .task {
            cookie = await model.webSettingsCookie()
            ready = true
        }
    }
}

private struct ConnectionSettingsWebView: UIViewRepresentable {
    let origin: URL
    let cookie: HTTPCookie
    let project: String?
    let scope: TeamScope
    let tab: String

    func makeCoordinator() -> Coordinator { Coordinator(origin: origin) }

    func makeUIView(context: Context) -> WKWebView {
        let configuration = WKWebViewConfiguration()
        configuration.websiteDataStore = .nonPersistent()
        let arguments = [project ?? "", scope.rawValue, tab]
        let data = (try? JSONEncoder().encode(arguments)) ?? Data("[]".utf8)
        let settings = String(decoding: data, as: UTF8.self)
        let script = """
        (() => {
          const [project, scope, tab] = \(settings);
          let seconds = 0;
          const timer = setInterval(async () => {
            const button = document.getElementById('settings-button');
            if (++seconds > 150) { clearInterval(timer); return; }
            if (!button || document.getElementById('workspace')?.hidden) return;
            if (typeof state === 'undefined' || !state.user || !state.loopStarted) return;
            clearInterval(timer);
            try {
              const picker = document.getElementById('host-project');
              if (project && picker && [...picker.options].some(option => option.value === project)) {
                state.project = project;
                state.scope = scope;
                picker.value = project;
                document.getElementById('host-scope').value = scope;
                await switchContext();
              }
            } finally {
              const target = document.querySelector('[data-settings="' + tab + '"]');
              if (target && !target.disabled) target.click();
              else button.click();
            }
          }, 200);
        })();
        """
        configuration.userContentController.addUserScript(
            WKUserScript(source: script, injectionTime: .atDocumentEnd, forMainFrameOnly: true))
        let view = WKWebView(frame: .zero, configuration: configuration)
        view.navigationDelegate = context.coordinator
        configuration.websiteDataStore.httpCookieStore.setCookie(cookie) { [weak view] in
            view?.load(URLRequest(url: origin))
        }
        return view
    }

    func updateUIView(_ uiView: WKWebView, context: Context) {}

    final class Coordinator: NSObject, WKNavigationDelegate {
        let origin: URL
        init(origin: URL) { self.origin = origin }

        func webView(_ webView: WKWebView, decidePolicyFor navigationAction: WKNavigationAction,
                     decisionHandler: @escaping (WKNavigationActionPolicy) -> Void) {
            let target = navigationAction.request.url
            if target?.scheme == origin.scheme, target?.host == origin.host, target?.port == origin.port {
                decisionHandler(.allow)
            } else {
                decisionHandler(.cancel)
                if navigationAction.navigationType == .linkActivated, let target, target.scheme == "https" {
                    UIApplication.shared.open(target)
                }
            }
        }
    }
}

private struct WorkspacePreferencesView: View {
    @ObservedObject var model: RemoteAgentModel
    let context: Bool
    @State private var saved: JSONValue?
    @State private var sideChat = true
    @State private var suggestions = false
    @State private var reasoning = false
    @State private var steps = ""
    @State private var customSteps = false
    @State private var working = false
    @State private var status: String?
    @State private var error: String?

    private var hasReasoning: Bool { model.capabilities.contains("settings.reasoning.v1") }
    private var hasSteps: Bool { model.capabilities.contains("settings.steps.v1") }

    private var changes: [String: JSONValue] {
        guard let saved else { return [:] }
        var result: [String: JSONValue] = [:]
        if context {
            if hasReasoning && reasoning != saved["carry_reasoning"].bool { result["carry_reasoning"] = .bool(reasoning) }
            let value = steps.trimmingCharacters(in: .whitespacesAndNewlines)
            if hasSteps && value != (saved["max_steps"].string ?? "") { result["max_steps"] = .string(value) }
        } else {
            if sideChat != (saved["side_chat"] != .bool(false)) { result["side_chat"] = .bool(sideChat) }
            if suggestions != saved["auto_suggestions"].bool { result["auto_suggestions"] = .bool(suggestions) }
        }
        return result
    }

    var body: some View {
        Form {
            if !model.capabilities.contains("suggestions.v1") {
                Text("当前服务器未提供工作区偏好设置。")
            } else {
                Section {
                    if context {
                        Toggle("请求时携带已有推理", isOn: $reasoning).disabled(!hasReasoning)
                        LabeledContent("每轮 Agent 步数") {
                            Menu(customSteps ? "自定义" : steps == "unlimited" ? "无限制" : "启动设置") {
                                Button("启动设置") { customSteps = false; steps = "" }
                                Button("无限制") { customSteps = false; steps = "unlimited" }
                                Button("自定义") {
                                    if steps.isEmpty || steps == "unlimited" { steps = "12" }
                                    customSteps = true
                                }
                            }
                            .accessibilityIdentifier("remote-agent-step-limit")
                        }
                        .disabled(!hasSteps)
                        if customSteps {
                            TextField("步数（1–512）", text: $steps)
                                .keyboardType(.numberPad)
                                .disabled(!hasSteps)
                        }
                    } else {
                        Toggle("独立只读侧聊", isOn: $sideChat)
                        Toggle("自动生成下一步建议", isOn: $suggestions)
                    }
                } footer: {
                    Text(context ? "可选择无限制、1–512 步或沿用服务器启动设置。下次任务生效。"
                         : "偏好按当前账号和工作区保存。侧聊和自动建议可在服务器 Web 对话中使用，会消耗模型额度。")
                }.disabled(saved == nil || working || !model.writable)
                if working { ProgressView() }
                if let error {
                    Text(error).foregroundStyle(.red)
                    if saved == nil { Button("重试") { Task { await load() } } }
                }
                if let status { Text(status).foregroundStyle(.secondary) }
                Button("保存") { Task { await save() } }
                    .disabled(changes.isEmpty || working || !model.writable || (context && customSteps && steps.isEmpty))
            }
        }
        .navigationTitle(context ? "模型与上下文" : "对话辅助")
        .task {
            if model.capabilities.contains("suggestions.v1") { await load() }
        }
    }

    private func apply(_ reply: JSONValue) {
        saved = reply
        sideChat = reply["side_chat"] != .bool(false)
        suggestions = reply["auto_suggestions"].bool
        reasoning = reply["carry_reasoning"].bool
        steps = reply["max_steps"].string ?? ""
        customSteps = !steps.isEmpty && steps != "unlimited"
    }

    private func load() async {
        working = true
        error = nil
        defer { working = false }
        do { apply(try await model.inspect("preferences")) }
        catch { self.error = error.localizedDescription }
    }

    private func save() async {
        let fields = changes
        guard !fields.isEmpty else { return }
        if let value = fields["max_steps"]?.string, !value.isEmpty && value != "unlimited",
           !(Int(value).map { (1...512).contains($0) && String($0) == value } ?? false) {
            error = "请输入 1–512、unlimited 或留空。"
            return
        }
        working = true
        error = nil
        status = nil
        defer { working = false }
        do {
            apply(try await model.inspect("preferences_save", fields: fields))
            status = "已保存"
        } catch { self.error = error.localizedDescription }
    }
}
