# Codex for iOS design implementation

Reference is the [Core flows board](https://www.figma.com/design/3YFaKBbRgePIa3WUGy7Pyz?node-id=1-140), designed in light mode at 390 × 844. The app targets iOS and iPadOS 18 or higher. It uses the existing authenticated Codex.cpp team API and the existing offline Wasm lab.

The phone uses the reference's project → session → conversation structure. Workspace inspection opens Files, Changes, or Terminal from the conversation. A wide iPad uses a fixed-width project sidebar and a centered reading column. Project names, files, tool calls, session history, provider models, pending approvals, and errors are supplied by the device or server.

The reference uses a warm paper surface, Inter text, Lora headings, one accent color, thin rules, and small outlined controls. Figma icon vectors are packaged in the asset catalog. The home indicator and status bar are provided by the OS. The font files retain their OFL notices under `Fonts/`. The app renders text and controls natively.

- The Files tab builds a searchable directory tree from the server's path list. The editor sends the read version as the save precondition and keeps the user's edits on errors. Local folders use the system directory picker and support browsing and text reading.
- Changes groups the hosted Git diff by file, renders hunk line numbers and added/removed lines, lists untracked files, and indicates server truncation. The server's existing path, size, and history limits still apply.
- The Terminal tab displays the selected tool's complete stored arguments and output via `tool_log`, tied to its session. It is read-only, as in the reference. For arbitrary local folders the execution screen offers a server connection or the separately verified offline lab.
- Shared and personal workspaces use the existing `personal` initialization and `scope` on relevant requests. Saved drafts and unconfirmed submissions are separated by server, account, project, scope, and session. Legacy drafts remain in the shared scope.
- The composer menu exposes workspace scope and project settings. Model selection and reasoning effort open in separate sheets. The model sheet starts at medium height and can expand to show a longer list. The approval card shows real arguments and has a Stop control when the server supplies a stoppable task. Switching files, model selection, and permission requests use ordinary system controls. Streamed text does not animate on each update. The compact layout keeps editing, approval, and review in their own content regions instead of scaling the desktop layout.
- There are no synthetic projects, results, durations, or model names in the app. Counts and timestamps from the reference are shown only when equivalent server data exists. The current release still requires a hosted service for general Agent use.

The Figma connector supplied renders for Projects, Sessions, Running, Files, Diff, Reasoning, Runtime, Model Picker, and Terminal. It returned the other frames' layer structure before the Starter plan limit blocked their individual renders. Approval, Editor, and Failed Task therefore use that structure and the neighboring visual rules. The login form and connection errors use the same typography and surfaces.

## Reproduce

Open the shared `CodexPrototype` Scheme. Use the [hosted fixture instructions](REMOTE.md) to start an isolated real Codex.cpp service with disposable credentials. Choose an iPhone 17e simulator to match the reference dimensions.

```sh
swiftc -DDEBUG App/Remote/{TeamAPI,TeamStorage,RemoteAgentModel}.swift \
  Tests/InspectorChecks.swift -o /tmp/codex-inspector-checks
/tmp/codex-inspector-checks "$fixture/connection.json"

(umask 077; cp "$fixture/connection.json" /tmp/codex-ios-simulator-connection.json)
xcodebuild -project CodexPrototype.xcodeproj -scheme CodexPrototype \
  -destination 'platform=iOS Simulator,id=<simulator UUID>' \
  -parallel-testing-enabled NO -only-testing:CodexPrototypeUITests/CodexRemoteUITests test
python3 Scripts/check-hosted-run.py "$fixture/state" sim-ui
```

## Observed results

- The iPhone 17e UI run matched the reference's 390 × 844 viewport. The attached screenshots are rendered simulator output, with fixture data from a real Codex.cpp service. The run covered sign-in, settings, restoring the same pending approval after foregrounding, approval, file browsing, editor navigation, Changes, full tool output, denial, and stop. The server recorded exactly three accepted submissions.
- The native Swift integration check covered tracked and untracked diffs, version-checked editing and stale-save refusal, full tool output, and isolation of both files and drafts between shared and personal workspaces.
- The before-feedback session capture retains the earlier button for comparison. The original 07-model capture shows the earlier joint sheet. The current Model control opens Choose model directly, and Reasoning opens just the effort list. The current UI omits “New session” when the active session is already empty. An existing conversation still provides the action from the recent sessions screen. The toolbox refresh, top-aligned terminal output, and diff counts were refined after capturing the original iPhone run.
- Reference samples show filled histories and multiple modified files. Simulator screenshots show the actual fixture data, including an initially empty session list and an untracked output file. The audit and screenshots are in [Logs/Figma](Logs/Figma).
- The iPad Pro 13-inch simulator verified both new-session states and separate Model and Reasoning destinations. Choosing High recorded one reasoning change and zero model changes on the server. The offline acceptance suite passed in the iPad simulator. The iOS device target built and was signed; physical-device verification is pending.
