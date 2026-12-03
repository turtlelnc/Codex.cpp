import SwiftUI
import UIKit
import UniformTypeIdentifiers

struct RemoteAgentView: View {

    @Environment(\.scenePhase) private var scenePhase
    @Environment(\.horizontalSizeClass) private var width
    @StateObject private var model = RemoteAgentModel()
    @State private var address = ""
    @State private var username = ""
    @State private var token = ""
    @State private var remember = false
    @State private var showServers = false
    @State private var creatingProject = false
    @State private var showProjectSettings = false
    @State private var showSettings = false
    @State private var showReasoning = false
    @State private var showPermissions = false
    @State private var showModelPicker = false
    @State private var showFolders = false
    @AppStorage("codex-local-folder-bookmarks") private var folderBookmarks = Data()
    @State private var localFolders: [URL] = []
    @State private var localFolder: URL?
    @State private var pendingPluginFolder: URL?
    @State private var localConversationDraft = ""
    @State private var localError: String?
    @State private var page = Page.projects
    @State private var showPlugins = false
    @State private var inspector: InspectorRoute?
    @State private var stopping: TeamJob?
    @State private var settingsError: String?
    @FocusState private var composing: Bool

    private enum Page { case projects, sessions, conversation }
    private struct InspectorRoute: Identifiable {
        let id = UUID()
        let tab: WorkspaceTab
        var log: WorkspaceLogTarget? = nil
    }

    var body: some View {
        GeometryReader { geometry in
            let wide = width == .regular && geometry.size.width >= 850
            HStack(spacing: 0) {
                if wide && model.project != nil && page != .projects {
                    projects.frame(width: 320)
                    Rectangle().fill(WorkspaceDesign.rule).frame(width: 1)
                }
                Group {
                    if page == .projects || model.project == nil { projects }
                    else { remoteWorkspace }
                }
                .frame(maxWidth: page == .conversation ? 760 : 680)
                .frame(maxWidth: .infinity, maxHeight: .infinity)
            }
        }
        .background(WorkspaceDesign.paper.ignoresSafeArea())
        .foregroundStyle(WorkspaceDesign.ink)
        .tint(WorkspaceDesign.accent)
        .sheet(isPresented: $showServers) {
            NavigationStack { connectionForm.toolbar { Button("Close") { showServers = false } } }
        }
        .sheet(isPresented: $creatingProject) {
            CreateProjectView { name in
                try await model.createProject(name)
                page = .sessions
            }
        }
        .sheet(isPresented: $showPlugins) {
            WorkspacePluginsView(model: model) { id in
                model.selectPlugin(id)
                showPlugins = false
            }
        }
        .sheet(isPresented: $showSettings, onDismiss: {
            if let folder = pendingPluginFolder {
                pendingPluginFolder = nil
                localConversationDraft = "帮我制作一个简单的 C++ 插件，统计选中文件的字节数。"
                localFolder = folder
            }
            Task { await model.refreshProjects() }
        }) {
            ApplicationSettingsView(model: model, createPlugin: openPluginConversation)
        }
        .sheet(isPresented: $showProjectSettings) {
            if let project = model.project { ProjectSettingsView(model: model, project: project) }
        }
        .sheet(isPresented: $showPermissions) {
            NavigationStack {
                List([ChatPermission.readonly, .workspace], id: \.self) { choice in
                    Button {
                        choosePermission(choice)
                        showPermissions = false
                    } label: {
                        Label(choice.title, systemImage: choice.symbol)
                    }
                    .accessibilityAddTraits(model.snapshot?.permission == choice.rawValue ? .isSelected : [])
                    .disabled(model.snapshot?.busy == true || model.working || model.selecting || !model.writable)
                }
                .navigationTitle("Permissions")
                .toolbar { Button("Done") { showPermissions = false } }
            }
            .presentationDetents([.medium])
        }
        .sheet(isPresented: $showReasoning) {
            if let project = model.project { reasoningOptions(project) }
        }
        .sheet(isPresented: $showModelPicker) {
            if let project = model.project {
                WorkspaceModelPicker(model: model, project: project)
                    .presentationDetents([.medium, .large])
                    .presentationDragIndicator(.visible)
            }
        }
        .fullScreenCover(item: $inspector) { route in
            if let project = model.project {
                WorkspaceInspector(model: model, project: project, scope: model.scope, initialLog: route.log,
                                   back: { inspector = nil }, tab: route.tab)
            }
        }
        .fullScreenCover(isPresented: Binding(get: { localFolder != nil }, set: { if !$0 { localFolder = nil } }),
                         onDismiss: { localConversationDraft = "" }) {
            if let localFolder {
                LocalAgentView(folder: localFolder, initialDraft: localConversationDraft,
                               title: isDefaultWorkspace(localFolder) ? "Default workspace" : nil)
            }
        }
        .fileImporter(isPresented: $showFolders, allowedContentTypes: [.folder]) { result in
            do {
                let url = try result.get()
                if !localFolders.contains(url) {
                    localFolders.append(url)
                    let opened = url.startAccessingSecurityScopedResource()
                    defer { if opened { url.stopAccessingSecurityScopedResource() } }
                    if let bookmark = try? url.bookmarkData() {
                        let stored = (try? JSONDecoder().decode([Data].self, from: folderBookmarks)) ?? []
                        if let encoded = try? JSONEncoder().encode(Array((stored + [bookmark]).suffix(30))) {
                            folderBookmarks = encoded
                        }
                    }
                }
                localFolder = url
            } catch { localError = error.localizedDescription }
        }
        .alert("Stop task?", isPresented: Binding(get: { stopping != nil }, set: { if !$0 { stopping = nil } }),
               presenting: stopping) { job in
            Button("Keep running", role: .cancel) {}
            Button("Stop task", role: .destructive) { Task { await model.stop(job) } }
        }
        .task {
            let stored = (try? JSONDecoder().decode([Data].self, from: folderBookmarks)) ?? []
            localFolders = stored.compactMap { data in
                var stale = false
                return try? URL(resolvingBookmarkData: data, relativeTo: nil, bookmarkDataIsStale: &stale)
            }
        }
        #if DEBUG
        .task {
            if ProcessInfo.processInfo.arguments.contains("--integration-form") {
                let input = ProcessInfo.processInfo.environment
                address = input["CODEX_TEST_SERVER"] ?? ""
                username = input["CODEX_TEST_USERNAME"] ?? ""
                token = input["CODEX_TEST_TOKEN"] ?? ""
                showServers = true
            }
        }
        #endif
        .task(id: scenePhase == .active && localFolder == nil) {
            guard scenePhase == .active, localFolder == nil else { return }
            while !Task.isCancelled {
                await model.refresh()
                let active = model.snapshot?.busy == true || model.latestJob?.active == true
                try? await Task.sleep(for: .milliseconds(active ? 200 : 2_000))
            }
        }
    }

    private var defaultWorkspaceLocation: URL? {
        guard let documents = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first else {
            return nil
        }
        let preferred = documents.appendingPathComponent("Default Workspace", isDirectory: true)
        let previous = documents.appendingPathComponent("Codex Plugin Drafts", isDirectory: true)
        var isDirectory: ObjCBool = false
        if !FileManager.default.fileExists(atPath: preferred.path),
           FileManager.default.fileExists(atPath: previous.path, isDirectory: &isDirectory),
           isDirectory.boolValue {
            return previous
        }
        return preferred
    }

    private func isDefaultWorkspace(_ folder: URL) -> Bool {
        guard let location = defaultWorkspaceLocation else { return false }
        return folder.resolvingSymlinksInPath().standardizedFileURL.path ==
            location.resolvingSymlinksInPath().standardizedFileURL.path
    }

    private func openDefaultWorkspace() throws -> URL {
        guard let folder = defaultWorkspaceLocation else { throw CocoaError(.fileNoSuchFile) }
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        localError = nil
        return folder
    }

    private func openPluginConversation() {
        do {
            pendingPluginFolder = try openDefaultWorkspace()
        } catch {
            localError = error.localizedDescription
        }
        showSettings = false
    }

    private var projects: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                HStack {
                    Text("Codex.cpp").font(WorkspaceDesign.heading(30))
                    Spacer()
                    Button { showSettings = true } label: {
                        WorkspaceIcon(name: "Settings", size: 23).frame(width: 44, height: 50, alignment: .trailing)
                    }.buttonStyle(.plain)
                    .accessibilityLabel("Settings")
                    .accessibilityIdentifier("application-settings")
                }
                WorkspaceRule().padding(.top, 13)
                Text("Your workspaces").font(WorkspaceDesign.heading()).padding(.top, 27)
                Text("Choose a project to start coding.").font(WorkspaceDesign.text(15))
                    .foregroundStyle(WorkspaceDesign.muted).padding(.top, 2)
                Button { showFolders = true } label: {
                    HStack(spacing: 12) {
                        WorkspaceIcon(name: "Plus")
                        Text("Open a folder")
                        Spacer()
                    }.padding(.horizontal, 15).frame(minHeight: 50)
                }.buttonStyle(WorkspaceActionStyle(prominent: true)).padding(.top, 20)
                    .accessibilityIdentifier("open-local-folder")
                if let localError { Text(localError).font(.footnote).foregroundStyle(WorkspaceDesign.red) }
                WorkspaceCaption(title: UIDevice.current.userInterfaceIdiom == .pad ? "On this iPad" : "On this iPhone")
                    .padding(.top, 31).padding(.bottom, 10)
                Button {
                    do { localFolder = try openDefaultWorkspace() }
                    catch { localError = error.localizedDescription }
                } label: {
                    projectRow("Default workspace", detail: "Local folder")
                }.buttonStyle(.plain).accessibilityIdentifier("default-workspace")
                WorkspaceRule()
                ForEach(localFolders.filter { !isDefaultWorkspace($0) }, id: \.self) { folder in
                    Button { localFolder = folder } label: {
                        projectRow(folder.lastPathComponent, detail: "Local folder")
                    }.buttonStyle(.plain)
                    WorkspaceRule()
                }
                HStack {
                    WorkspaceCaption(title: "Connected workspaces")
                    Spacer()
                    if model.connected && model.writable {
                        Button("New project") { creatingProject = true }
                    }
                }.padding(.top, 30).padding(.bottom, 10)
                ForEach(model.projects, id: \.self) { project in
                    Button {
                        page = .sessions
                        Task { if model.project != project { await model.open(project) } }
                    } label: {
                        projectRow(project, detail: hostName)
                    }.buttonStyle(.plain).accessibilityIdentifier("project-\(project)")
                    WorkspaceRule()
                }
                Button { showServers = true } label: {
                    HStack(spacing: 12) {
                        WorkspaceIcon(name: "Terminal")
                        VStack(alignment: .leading, spacing: 4) {
                            Text("Connect to a server").font(WorkspaceDesign.text(15, weight: .medium))
                            Text("Codex.cpp team service").font(WorkspaceDesign.text(12)).foregroundStyle(WorkspaceDesign.muted)
                        }
                        Spacer()
                        WorkspaceIcon(name: "Right", size: 15)
                    }.padding(.horizontal, 15).frame(minHeight: 58)
                }.buttonStyle(WorkspaceActionStyle()).accessibilityIdentifier("open-server-form")
                    .padding(.top, 14)
            }.padding(.horizontal, 24).padding(.bottom, 24)
        }
    }

    private var hostName: String {
        guard let origin = model.endpoint?.origin else { return "" }
        return URL(string: origin)?.host ?? origin
    }

    private func projectRow(_ name: String, detail: String) -> some View {
        HStack(spacing: 12) {
            WorkspaceIcon(name: "Folder").frame(width: 42, height: 42)
                .background(WorkspaceDesign.soft, in: RoundedRectangle(cornerRadius: 10))
            VStack(alignment: .leading, spacing: 4) {
                Text(name).font(WorkspaceDesign.text(16, weight: .semibold)).lineLimit(1)
                Text(detail).font(WorkspaceDesign.text(12)).foregroundStyle(WorkspaceDesign.muted).lineLimit(1)
            }
            Spacer()
            WorkspaceIcon(name: "Right", size: 15)
        }.frame(minHeight: 68).contentShape(Rectangle())
    }

    private var remoteWorkspace: some View {
        VStack(spacing: 0) {
            WorkspaceHeader(title: model.project ?? "Workspace", subtitle: "\(model.scope == .shared ? "Shared" : "Personal") · \(hostName)",
                            backIcon: "Menu", back: {
                composing = false
                if page == .conversation { page = .sessions }
                else { page = .projects }
            }) {
                HStack(spacing: 8) {
                    Button { showSettings = true } label: {
                        WorkspaceIcon(name: "Settings", size: 18).frame(width: 36, height: 44)
                    }.buttonStyle(.plain).accessibilityLabel("Settings")
                    Button { inspector = InspectorRoute(tab: .files) } label: {
                        WorkspaceIcon(name: "Panel").frame(width: 36, height: 44)
                    }.buttonStyle(.plain).accessibilityLabel("Workspace").accessibilityIdentifier("workspace-inspector")
                }
            }
            if let state = model.snapshot {
                if page == .sessions && !state.busy {
                    sessionList(state)
                } else {
                    conversation(state)
                }
                if let pending = state.approval {
                    approvalCard(pending)
                } else {
                    composer(state)
                }
            } else if let message = model.message {
                VStack(spacing: 12) {
                    Text(message)
                    Button(model.needsLogin ? "Sign in" : "Retry") {
                        if model.needsLogin { showServers = true }
                        else { Task { await model.refresh() } }
                    }
                }.padding(24).frame(maxHeight: .infinity)
            } else {
                ProgressView().frame(maxHeight: .infinity)
            }
        }
    }

    private func selectScope(_ scope: TeamScope) {
        guard let project = model.project else { return }
        Task {
            await model.open(project, scope: scope)
            if model.scope == scope { page = .sessions }
        }
    }

    private func sessionList(_ state: TeamSnapshot) -> some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                Text("What shall we build?").font(WorkspaceDesign.heading())
                Text("Start a session in this workspace.").font(WorkspaceDesign.text(15))
                    .foregroundStyle(WorkspaceDesign.muted).padding(.top, 3)
                if !state.sessions.isEmpty {
                    WorkspaceCaption(title: "Recent sessions").padding(.top, 42).padding(.bottom, 7)
                    ForEach(state.sessions) { session in
                        Button {
                            if session.id != state.session { model.select(session: session.id) }
                            page = .conversation
                        } label: {
                            HStack {
                                Text(session.title).font(WorkspaceDesign.text(15, weight: .medium)).lineLimit(2)
                                Spacer()
                                WorkspaceIcon(name: "Right", size: 15)
                            }.frame(minHeight: 62).contentShape(Rectangle())
                        }.buttonStyle(.plain)
                        WorkspaceRule()
                    }
                }
                if !state.session.isEmpty {
                    Button {
                        model.select(session: nil)
                        page = .conversation
                        composing = true
                    } label: {
                        HStack(spacing: 11) {
                            WorkspaceIcon(name: "Plus")
                            Text("New session")
                            Spacer()
                        }.padding(.horizontal, 12)
                    }.buttonStyle(WorkspaceActionStyle()).disabled(!model.writable || model.working).padding(.top, 30)
                }
            }.padding(.horizontal, 24).padding(.top, 38).padding(.bottom, 20)
        }
    }

    private func conversation(_ state: TeamSnapshot) -> some View {
        GeometryReader { viewport in
            ScrollViewReader { proxy in
                ScrollView {
                    LazyVStack(alignment: .leading, spacing: 20) {
                        if model.selecting { ProgressView() }
                        if state.truncated { Text("Earlier messages are outside the server’s history window.").font(.caption) }
                        ForEach(state.rows) { row in
                            if row.kind == "tool" {
                                let code = row.output.flatMap(exitCode)
                                ConversationToolRow(id: "workspace-tool-log-\(row.id)", title: row.text,
                                                    summary: code.map { "Exit \($0)" } ??
                                                        (row.output == nil ? "Running" : "Output available"),
                                                    details: row.details, failed: code.map { $0 != 0 } == true) {
                                    guard let call = row.callID else { return row.details ?? "" }
                                    let log = try await model.inspect("tool_log", fields: [
                                        "session_id": .string(state.session), "call_id": .string(call)
                                    ])
                                    return [log["arguments"].display,
                                            log["output"] == .null ? "Waiting for tool output" : log["output"].display]
                                        .joined(separator: "\n\n")
                                }
                            } else if row.kind == "user" || row.kind == "assistant" {
                                ChatMessage(text: row.text, user: row.kind == "user", viewport: viewport.size.width)
                            }
                        }
                        if !state.streaming.isEmpty {
                            ChatMessage(text: state.streaming, user: false, viewport: viewport.size.width)
                        }
                        if state.rows.contains(where: showsReviewAfterTool) {
                            Button { inspector = InspectorRoute(tab: .changes) } label: {
                                HStack {
                                    WorkspaceIcon(name: "File")
                                    Text("Review changes")
                                    Spacer()
                                    WorkspaceIcon(name: "Right", size: 15)
                                }.padding(.horizontal, 14)
                            }.buttonStyle(WorkspaceActionStyle())
                        }
                        if state.busy && state.approval == nil {
                            Text("Working…").font(WorkspaceDesign.text(14)).foregroundStyle(WorkspaceDesign.muted)
                        }
                        Color.clear.frame(height: 1).id("end-of-conversation")
                    }
                    .font(WorkspaceDesign.text(16)).padding(.horizontal, 24).padding(.top, 23).padding(.bottom, 14)
                }
                .scrollDismissesKeyboard(.interactively)
                .onChange(of: state.rows.count) { _, _ in proxy.scrollTo("end-of-conversation", anchor: .bottom) }
                .onChange(of: state.streaming) { _, _ in proxy.scrollTo("end-of-conversation", anchor: .bottom) }
                .onChange(of: state.session) { _, _ in proxy.scrollTo("end-of-conversation", anchor: .bottom) }
            }
        }
    }

    private func showsReviewAfterTool(_ row: TeamRow) -> Bool {
        guard row.kind == "tool", let output = row.output else { return false }
        return exitCode(output) == 0 || (row.text == "write_file" && output.hasPrefix("OK: wrote "))
    }

    private func exitCode(_ output: String) -> Int? {
        guard output.hasPrefix("exit_code=") else { return nil }
        return output.dropFirst("exit_code=".count).split(whereSeparator: \.isWhitespace).first.flatMap { Int($0) }
    }

    private func approvalCard(_ approval: TeamApproval) -> some View {
        VStack(alignment: .leading, spacing: 15) {
            HStack {
                WorkspaceIcon(name: "Lock", size: 22)
                Text(approval.tool == "shell" ? "Approve command" : "Approve tool operation")
                    .font(WorkspaceDesign.text(20, weight: .semibold))
            }
            Text("This task requests permission to execute:").font(WorkspaceDesign.text(14))
            ScrollView {
                Text(verbatim: approval.arguments).font(.system(size: 13, design: .monospaced))
                    .textSelection(.enabled).frame(maxWidth: .infinity, alignment: .leading).padding(11)
            }.frame(minHeight: 60, idealHeight: 76, maxHeight: 120)
                .background(WorkspaceDesign.soft, in: RoundedRectangle(cornerRadius: 8))
            LabeledContent("Workspace", value: model.project ?? "")
            WorkspaceRule()
            LabeledContent("Permission", value: "Allow once")
            HStack(spacing: 11) {
                Button("Deny") { Task { await model.approve(approval, allow: false) } }
                    .buttonStyle(WorkspaceActionStyle())
                Button("Allow once") { Task { await model.approve(approval, allow: true) } }
                    .buttonStyle(WorkspaceActionStyle(prominent: true))
                    .accessibilityIdentifier("approve-operation")
            }.disabled(model.working || !model.writable || model.needsLogin)
            if let message = model.message, model.stale || message.hasPrefix("HTTP") {
                Text(message).font(.footnote).foregroundStyle(WorkspaceDesign.red)
            }
            HStack {
                Text("Waiting for your decision").font(WorkspaceDesign.text(13))
                    .foregroundStyle(WorkspaceDesign.muted)
                    .accessibilityIdentifier("pending-job")
                    .accessibilityValue(model.snapshot?.activeJobID ?? "")
                Spacer()
                if let job = model.stoppable, model.boundStop {
                    Button("Stop") { stopping = job }
                        .accessibilityLabel("Stop current task")
                        .accessibilityIdentifier("stop-job-menu")
                }
            }
        }
        .font(WorkspaceDesign.text(14)).padding(16)
        .background(WorkspaceDesign.card, in: RoundedRectangle(cornerRadius: 16))
        .overlay(alignment: .top) { Rectangle().fill(WorkspaceDesign.accent).frame(height: 4) }
        .clipShape(RoundedRectangle(cornerRadius: 16)).padding(.horizontal, 16).padding(.bottom, 20)
    }

    private func composer(_ state: TeamSnapshot) -> some View {
        let active = state.busy || model.latestJob?.active == true
        return VStack(alignment: .leading, spacing: 7) {
            if let message = model.message, model.stale || model.pending != nil || model.needsLogin {
                HStack {
                    Text(message).font(.caption).lineLimit(3)
                    Spacer()
                    Button(model.needsLogin ? "Sign in" : "Retry") {
                        if model.needsLogin { showServers = true } else { Task { await model.refresh() } }
                    }.font(.caption)
                }
            }
            if !state.error.isEmpty || model.latestJob?.status == "failed" {
                Text(model.latestJob?.error.isEmpty == false ? model.latestJob?.error ?? state.error : state.error)
                    .font(.footnote).foregroundStyle(WorkspaceDesign.red)
                Button("Retry task") { model.restoreFailedDraft(); composing = true }
                    .font(.footnote).disabled(!model.draft.isEmpty)
            }
            if let settingsError { Text(settingsError).font(.footnote).foregroundStyle(WorkspaceDesign.red) }
            if let error = model.pluginSelectionError {
                Text(error).font(.footnote).foregroundStyle(WorkspaceDesign.red)
            }
            if let job = model.currentPluginJob, let plugin = job.requestedPlugin, !job.active {
                if let call = job.pluginCall {
                    HStack {
                        Text(call.exitCode == 0 ? "@\(plugin) tool ran" : "@\(plugin) tool returned an error")

                    }.font(.caption)
                } else if job.status == "completed" {
                    Text("No @\(plugin) tool was called").font(.caption)
                }
            }
            if let plugin = model.draftPlugin {
                HStack {
                    Text("@\(plugin)").accessibilityIdentifier("selected-plugin")
                    Button { model.selectPlugin(nil) } label: { Image(systemName: "xmark.circle") }
                        .accessibilityLabel("Remove plugin").disabled(model.pending != nil || model.working)
                }.font(.caption)
            }
            if let pending = model.pending {
                Text(pending.text).font(.caption).lineLimit(2)
            }
            VStack(spacing: 7) {
                ChatComposerField(text: Binding(get: { model.draft }, set: model.setDraft), focus: $composing,
                                  prompt: active ? "Send a follow-up…" : "Describe the change you want…",
                                  identifier: "task-draft", disabled: !model.writable || model.selecting,
                                  commands: commands(for: state, active: active), catalogScope: [model.endpoint?.origin ?? "", model.project ?? "",
                                                 model.scope.rawValue, state.session].joined(separator: "|"),
                                  loadPlugins: {
                                      guard model.supportsPluginSelection else { return [] }
                                      let result = try await model.inspect("plugin_catalog")
                                      return result["plugins"].items.compactMap { entry in
                                          guard let id = entry["id"].string,
                                                id.range(of: #"^[a-z0-9][a-z0-9._-]{0,127}$"#, options: .regularExpression) != nil else { return nil }
                                          return ComposerPlugin(id: id, detail: entry["description"].string ?? "Use this plugin")
                                      }
                                  }, selectPlugin: { model.selectPlugin($0) })
                WorkspaceRule()
                HStack(spacing: 13) {
                    Menu {
                        Button("Browse files") { inspector = InspectorRoute(tab: .files) }
                        Button("Review changes") { inspector = InspectorRoute(tab: .changes) }
                        Button("Tool output") { inspector = InspectorRoute(tab: .terminal) }
                        if model.supportsPluginSelection { Button("Plugins") { showPlugins = true } }
                        Button("Shared workspace") { selectScope(.shared) }
                        Button("Personal workspace") { selectScope(.personal) }
                        Button("Model & permissions") { showProjectSettings = true }
                    } label: { WorkspaceIcon(name: "Plus") }
                        .accessibilityLabel("Workspace actions")
                    Button { showModelPicker = true } label: {
                        HStack(spacing: 5) {
                            Text(state.model.isEmpty ? "Model" : state.model).lineLimit(1)
                            WorkspaceIcon(name: "Down", size: 14)
                        }
                    }.buttonStyle(.plain).accessibilityIdentifier("project-settings")
                    Button { settingsError = nil; showReasoning = true } label: {
                        HStack(spacing: 5) {
                            Text(state.reasoning.isEmpty ? "Default" : state.reasoning.capitalized).lineLimit(1)
                            WorkspaceIcon(name: "Down", size: 14)
                        }.foregroundStyle(WorkspaceDesign.muted)
                    }.buttonStyle(.plain).accessibilityLabel("Reasoning effort").accessibilityIdentifier("reasoning-settings")
                    ChatPermissionMenu(permission: ChatPermission(rawValue: state.permission) ?? .workspace,
                                       choose: choosePermission)
                        .disabled(active || model.working || model.selecting || !model.writable)
                    Spacer()
                    Button {
                        if model.pending == nil,
                           let command = ComposerCommand.matching(model.draft, in: commands(for: state, active: active)) {
                            model.setDraft("")
                            command.run()
                        } else if active && model.pending == nil { stopping = model.stoppable }
                        else {
                            composing = false
                            page = .conversation
                            Task { await model.send() }
                        }
                    } label: {
                        WorkspaceIcon(name: active && model.pending == nil ? "Stop" : "Up", size: 21)
                            .foregroundStyle(.white).frame(width: 40, height: 40)
                            .background(WorkspaceDesign.accent, in: RoundedRectangle(cornerRadius: 11))
                    }
                    .buttonStyle(.plain)
                    .disabled(model.working || model.selecting || model.needsLogin || !model.writable ||
                              (model.pending == nil && (active ? !model.boundStop || model.stoppable == nil :
                               model.draft.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)))
                    .opacity(model.pending == nil && !active && model.draft.isEmpty ? 0.6 : 1)
                    .accessibilityLabel(model.pending != nil ? "Confirm or retry" : active ? "Stop current task" : "Send")
                    .accessibilityIdentifier(active && model.pending == nil ? "stop-job" : "send-task")
                }.font(WorkspaceDesign.text(13, weight: .medium))
            }
            .padding(11).background(WorkspaceDesign.card, in: RoundedRectangle(cornerRadius: 18))
            .overlay { RoundedRectangle(cornerRadius: 18).strokeBorder(WorkspaceDesign.rule) }
        }.padding(.horizontal, 16).padding(.bottom, 5)
    }

    private func choosePermission(_ choice: ChatPermission) {
        guard let project = model.project, model.snapshot?.busy != true,
              !model.working, !model.selecting, model.writable else { return }
        settingsError = nil
        Task {
            do {
                try await model.changeProjectSetting("permission", project: project,
                                                     fields: ["permission": .string(choice.rawValue)])
            } catch { settingsError = error.localizedDescription }
        }
    }

    private func commands(for state: TeamSnapshot, active: Bool) -> [ComposerCommand] {
        var commands = [
            ComposerCommand(name: "/files", detail: "Browse workspace files") { inspector = InspectorRoute(tab: .files) },
            ComposerCommand(name: "/diff", detail: "Review changes") { inspector = InspectorRoute(tab: .changes) },
            ComposerCommand(name: "/tools", detail: "Open tool logs") { inspector = InspectorRoute(tab: .terminal) },
            ComposerCommand(name: "/effort", detail: "Choose reasoning effort") { settingsError = nil; showReasoning = true },
            ComposerCommand(name: "/model", detail: "Choose a model") { showModelPicker = true },
            ComposerCommand(name: "/provider", detail: "Open model provider settings") { showProjectSettings = true },
            ComposerCommand(name: "/sessions", detail: "Browse workspace sessions") { page = .sessions },
            ComposerCommand(name: "/resume", detail: "Open a saved session") { page = .sessions },
            ComposerCommand(name: "/settings", detail: "Open workspace settings") { showProjectSettings = true }
        ]
        if model.supportsPluginSelection {
            commands.append(ComposerCommand(name: "/plugins", detail: "Browse available plugins") { showPlugins = true })
        }
        if !active && !model.working && !model.selecting && model.writable {
            commands.append(ComposerCommand(name: "/permissions", detail: "Choose workspace permissions") { showPermissions = true })
        }
        if !active && !model.working && !model.selecting && model.writable && !state.session.isEmpty {
            for name in ["/new", "/clear"] {
                commands.append(ComposerCommand(name: name, detail: "Start a new session") {
                    model.select(session: nil)
                    page = .conversation
                    composing = true
                })
            }
        }
        if let last = state.rows.last(where: { $0.kind == "assistant" }) {
            commands.append(ComposerCommand(name: "/copy", detail: "Copy the last reply as Markdown") {
                UIPasteboard.general.string = last.text
            })
        }
        return commands
    }

    private func reasoningOptions(_ project: String) -> some View {
        VStack(alignment: .leading, spacing: 16) {
            HStack {
                Text("Reasoning effort").font(WorkspaceDesign.text(23, weight: .semibold))
                Spacer()
                Button { showReasoning = false } label: { WorkspaceIcon(name: "Close") }.accessibilityLabel("Close")
            }
            WorkspaceRule()
            ForEach(["low", "medium", "high"], id: \.self) { effort in
                Button {
                    Task {
                        do {
                            try await model.changeProjectSetting("reasoning", project: project, fields: ["effort": .string(effort)])
                            settingsError = nil
                        } catch { settingsError = error.localizedDescription }
                    }
                } label: {
                    HStack {
                        Text(effort == "low" ? "Light" : effort.capitalized)
                        Spacer()
                        if model.snapshot?.reasoning == effort { WorkspaceIcon(name: "Check", size: 16) }
                    }.padding(12)
                    .background(model.snapshot?.reasoning == effort ? WorkspaceDesign.selected : .clear,
                                in: RoundedRectangle(cornerRadius: 10))
                }.buttonStyle(.plain).disabled(!model.writable || model.snapshot?.busy == true || model.working)
            }
            if let settingsError { Text(settingsError).font(.footnote).foregroundStyle(WorkspaceDesign.red) }
        }
        .padding(24).frame(maxHeight: .infinity, alignment: .top)
        .background(WorkspaceDesign.paper).presentationDragIndicator(.visible)
        .presentationDetents([.medium, .large])
    }
    private var connectionForm: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 16) {
                Text("Connect to a server").font(WorkspaceDesign.heading(27))
                WorkspaceRule()
                TextField("https://server.example", text: $address)
                    .textContentType(.URL).keyboardType(.URL).textInputAutocapitalization(.never)
                    .autocorrectionDisabled().accessibilityIdentifier("server-address").modifier(ConnectionField())
                TextField("Username", text: $username)
                    .textContentType(.username).textInputAutocapitalization(.never).autocorrectionDisabled()
                    .accessibilityIdentifier("server-username").modifier(ConnectionField())
                SecureField("Access token", text: $token)
                    .accessibilityIdentifier("server-token").modifier(ConnectionField())
                Toggle("Save the token in Keychain", isOn: $remember)
                if let message = model.message { Text(message).font(.footnote).foregroundStyle(WorkspaceDesign.red) }
                Button(model.working ? "Connecting…" : "Connect") {
                    Task {
                        let connected = await model.connect(address: address, username: username,
                                                            token: token, remember: remember)
                        if connected { token = ""; showServers = false; page = .projects }
                    }
                }.buttonStyle(WorkspaceActionStyle(prominent: true))
                    .disabled(model.working || address.isEmpty || username.isEmpty)
                    .accessibilityIdentifier("connect-server")
                if !model.servers.isEmpty {
                    WorkspaceCaption(title: "Saved servers").padding(.top, 10)
                    ForEach(model.servers, id: \.self) { server in
                        HStack {
                            Button {
                                address = server.origin
                                username = server.username
                                token = ""
                            } label: {
                                VStack(alignment: .leading, spacing: 4) {
                                    Text(server.origin)
                                    Text(server.username).foregroundStyle(WorkspaceDesign.muted).font(.caption)
                                }
                            }.buttonStyle(.plain)
                            Spacer()
                            Button(role: .destructive) { Task { await model.forget(server) } } label: {
                                Image(systemName: "trash")
                            }.buttonStyle(.plain).accessibilityLabel("Remove saved server and token")
                        }.frame(minHeight: 44)
                        WorkspaceRule()
                    }
                }
            }.padding(24)
        }.background(WorkspaceDesign.paper.ignoresSafeArea())
    }

    private struct ConnectionField: ViewModifier {
        func body(content: Content) -> some View {
            content.padding(.horizontal, 13).frame(minHeight: 46)
                .background(WorkspaceDesign.card, in: RoundedRectangle(cornerRadius: 10))
                .overlay { RoundedRectangle(cornerRadius: 10).strokeBorder(WorkspaceDesign.rule) }
        }
    }
}
