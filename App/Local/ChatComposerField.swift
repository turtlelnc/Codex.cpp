import SwiftUI

struct ComposerCommand {
    let name: String
    let detail: String
    let run: () -> Void

    static func matching(_ input: String, in commands: [Self]) -> Self? {
        let name = input.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        return commands.first { $0.name == name }
    }
}

struct ComposerPlugin: Identifiable {
    let id: String
    let detail: String
}

struct ChatComposerField: View {
    @Binding var text: String
    let focus: FocusState<Bool>.Binding
    let prompt: String
    let identifier: String
    let disabled: Bool
    let commands: [ComposerCommand]
    let catalogScope: String
    let loadPlugins: () async throws -> [ComposerPlugin]
    var selectPlugin: (String) -> Void = { _ in }

    @State private var selection: TextSelection?
    @State private var plugins: [ComposerPlugin] = []
    @State private var catalogError: String?
    @State private var loadedScope: String?
    @State private var active = 0
    @State private var dismissedText: String?

    private struct Token {
        let range: Range<String.Index>
        let query: String
    }

    private struct Choice: Identifiable {
        let id: String
        let detail: String
        let select: () -> Void
    }

    private var mention: Token? {
        let end: String.Index
        if let selection, case .selection(let range) = selection.indices,
           range.isEmpty, let valid = range.lowerBound.samePosition(in: text) {
            end = valid
        } else {
            end = text.endIndex
        }
        let prefix = text[..<end]
        guard let start = prefix.lastIndex(of: "@"),
              start == prefix.startIndex || prefix[prefix.index(before: start)].isWhitespace else { return nil }
        let query = String(prefix[prefix.index(after: start)...])
        guard query.range(of: #"^[a-zA-Z0-9._-]*$"#, options: .regularExpression) != nil else { return nil }
        return Token(range: start..<end, query: query)
    }

    private var showing: Bool { focus.wrappedValue && !disabled && dismissedText != text }

    private var choices: [Choice] {
        guard showing else { return [] }
        if let mention {
            guard loadedScope == catalogScope else { return [] }
            return plugins.filter { mention.query.isEmpty || $0.id.localizedCaseInsensitiveContains(mention.query) }
                .map { plugin in
                    Choice(id: "@"+plugin.id, detail: plugin.detail) { insert(plugin, at: mention.range) }
                }
        }
        guard text.first == "/", !text.contains(where: \.isWhitespace) else { return [] }
        return commands.filter { $0.name.hasPrefix(text.lowercased()) }.map { command in
            Choice(id: command.name, detail: command.detail) {
                text = ""
                command.run()
            }
        }
    }

    private var catalogRequest: String? {
        showing && mention != nil ? catalogScope : nil
    }

    var body: some View {
        let rows = choices
        VStack(alignment: .leading, spacing: 6) {
            if !rows.isEmpty {
                ScrollViewReader { proxy in
                    ScrollView {
                        VStack(alignment: .leading, spacing: 0) {
                            ForEach(Array(rows.enumerated()), id: \.element.id) { index, row in
                                Button(action: row.select) {
                                    VStack(alignment: .leading, spacing: 2) {
                                        Text(row.id).font(WorkspaceDesign.text(14, weight: .medium))
                                        Text(row.detail).font(WorkspaceDesign.text(12))
                                            .foregroundStyle(WorkspaceDesign.muted)
                                    }
                                    .frame(maxWidth: .infinity, alignment: .leading)
                                    .padding(.horizontal, 10).padding(.vertical, 7)
                                    .background(index == active ? WorkspaceDesign.soft : .clear)
                                    .contentShape(Rectangle())
                                }
                                .buttonStyle(.plain)
                                .accessibilityIdentifier("composer-choice-"+row.id)
                                .id(index)
                            }
                        }
                    }
                    .frame(height: min(172, CGFloat(rows.count) * 49))
                    .background(WorkspaceDesign.card)
                    .onChange(of: active) { _, index in proxy.scrollTo(index) }
                }
            } else if showing && mention != nil {
                Text(loadedScope != catalogScope ? "Loading plugins…" : catalogError ?? "No matching plugins")
                    .font(WorkspaceDesign.text(12)).foregroundStyle(WorkspaceDesign.muted)
                    .padding(.horizontal, 10)
            }
            TextField("", text: $text, selection: $selection,
                      prompt: Text(prompt).foregroundStyle(WorkspaceDesign.muted), axis: .vertical)
                .lineLimit(2...5).font(WorkspaceDesign.text(15))
                .disabled(disabled)
                .focused(focus)
                .accessibilityIdentifier(identifier)
                .padding(.top, 5).padding(.bottom, 1)
                .onKeyPress(.upArrow) { move(-1, count: rows.count) }
                .onKeyPress(.downArrow) { move(1, count: rows.count) }
                .onKeyPress(.return) {
                    guard rows.indices.contains(active) else { return .ignored }
                    rows[active].select()
                    return .handled
                }
                .onKeyPress(.escape) {
                    guard !rows.isEmpty else { return .ignored }
                    dismissedText = text
                    return .handled
                }
        }
        .onChange(of: text) { _, _ in dismissedText = nil }
        .onChange(of: rows.map(\.id)) { _, _ in active = 0 }
        .task(id: catalogRequest) {
            guard let scope = catalogRequest else { return }
            loadedScope = nil
            catalogError = nil
            do {
                let results = try await loadPlugins()
                try Task.checkCancellation()
                plugins = results
                loadedScope = scope
            } catch {
                guard !Task.isCancelled else { return }
                plugins = []
                catalogError = error.localizedDescription
                loadedScope = scope
            }
        }
    }

    private func move(_ offset: Int, count: Int) -> KeyPress.Result {
        guard count > 0 else { return .ignored }
        active = (active + offset + count) % count
        return .handled
    }

    private func insert(_ plugin: ComposerPlugin, at range: Range<String.Index>) {
        let before = String(text[..<range.lowerBound]) + "@" + plugin.id + " "
        let updated = before + text[range.upperBound...]
        text = updated
        selection = TextSelection(insertionPoint: updated.index(updated.startIndex, offsetBy: before.count))
        selectPlugin(plugin.id)
        focus.wrappedValue = true
    }
}
