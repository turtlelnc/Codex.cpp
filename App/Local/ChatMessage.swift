import SwiftUI

enum ChatPermission: String, CaseIterable {
    case workspace
    case readonly
    case full

    var title: String {
        switch self {
        case .workspace: return "Workspace write"
        case .readonly: return "Read only"
        case .full: return "Full Access"
        }
    }

    var symbol: String {
        switch self {
        case .readonly: return "lock"
        case .workspace: return "pencil"
        case .full: return "exclamationmark.shield"
        }
    }

    var allowsWorkspaceWrites: Bool { self != .readonly }
}

struct ChatPermissionMenu: View {
    let permission: ChatPermission
    var allowsFullAccess = false
    let choose: (ChatPermission) -> Void

    var body: some View {
        Menu {
            ForEach(ChatPermission.allCases.filter { allowsFullAccess || $0 != .full }, id: \.self) { option in
                Button { choose(option) } label: {
                    Label(option.title, systemImage: option.symbol)
                        .accessibilityAddTraits(option == permission ? .isSelected : [])
                }
            }
        } label: {
            Image(systemName: permission.symbol)
                .foregroundStyle(permission == .full ? WorkspaceDesign.accent : WorkspaceDesign.ink)
                .frame(minWidth: 28, minHeight: 30)
        }
        .accessibilityLabel("Permissions")
        .accessibilityValue(permission.title)
        .accessibilityIdentifier("chat-permissions")
    }
}

struct ChatMessage: View {
    let text: String
    let user: Bool
    let viewport: CGFloat
    @State private var mathHeight: CGFloat = 0

    private var userWidth: CGFloat {
        let available = max(1, viewport - 48)
        return UIDevice.current.userInterfaceIdiom == .pad ? min(available, max(1, viewport / 2)) : available
    }

    var body: some View {
        Group {
            if MathMarkdownView.containsMath(text) ||
                text.range(of: #"(?m)^[^\r\n]*\|[^\r\n]*\r?\n[ \t]*\|?[ \t]*:?-+:?(?:[ \t]*\|[ \t]*:?-+:?)*[ \t]*\|?[ \t]*\r?$"#,
                           options: .regularExpression) != nil {
                ZStack(alignment: user ? .trailing : .leading) {
                    if mathHeight == 0 {
                        ChatMarkdown(text: text, compactCode: user)
                            .frame(maxWidth: user ? userWidth : .infinity,
                                   alignment: user ? .trailing : .leading)
                    }
                    MathMarkdownView(text: text, user: user, height: $mathHeight)
                        .frame(maxWidth: user ? userWidth : .infinity)
                        .frame(height: max(1, mathHeight))
                        .opacity(mathHeight == 0 ? 0 : 1)
                        .accessibilityHidden(mathHeight == 0)
                }
                .frame(maxWidth: .infinity, alignment: user ? .trailing : .leading)
            } else if user {
                FittedMessageLayout(maximum: userWidth) {
                    ChatMarkdown(text: text, compactCode: true).padding(14)
                }
                .background(WorkspaceDesign.soft, in: RoundedRectangle(cornerRadius: 14))
                .accessibilityElement(children: .contain)
                .accessibilityIdentifier("user-chat-message")
                .frame(maxWidth: .infinity, alignment: .trailing)
            } else {
                ChatMarkdown(text: text, compactCode: false)
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .accessibilityIdentifier("assistant-chat-message")
            }
        }
    }
}

private struct FittedMessageLayout: Layout {
    let maximum: CGFloat

    func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
        guard let message = subviews.first else { return .zero }
        return message.sizeThatFits(wrappingProposal(proposal, for: message))
    }

    func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
        guard let message = subviews.first else { return }
        message.place(at: CGPoint(x: bounds.midX, y: bounds.minY), anchor: .top,
                      proposal: wrappingProposal(proposal, for: message))
    }

    private func wrappingProposal(_ proposal: ProposedViewSize, for message: LayoutSubview) -> ProposedViewSize {
        let ideal = message.sizeThatFits(.unspecified)
        return ProposedViewSize(width: min(ideal.width, maximum, proposal.width ?? maximum), height: nil)
    }
}

private struct ChatMarkdown: View {
    let text: String
    let compactCode: Bool

    private enum Block {
        case paragraph(String)
        case heading(Int, String)
        case list(String, String)
        case quote(String)
        case code(String)
        case rule
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 9) {
            ForEach(Array(blocks.enumerated()), id: \.offset) { _, block in
                switch block {
                case .paragraph(let value):
                    inline(value)
                case .heading(let level, let value):
                    inline(value)
                        .font(WorkspaceDesign.text(level == 1 ? 24 : level == 2 ? 20 : 17, weight: .semibold))
                        .accessibilityAddTraits(.isHeader)
                case .list(let marker, let value):
                    HStack(alignment: .firstTextBaseline, spacing: 7) {
                        Text(marker).foregroundStyle(WorkspaceDesign.muted)
                        inline(value)
                    }
                case .quote(let value):
                    inline(value)
                        .foregroundStyle(WorkspaceDesign.muted)
                        .padding(.leading, 10)
                        .overlay(alignment: .leading) {
                            Rectangle().fill(WorkspaceDesign.rule).frame(width: 2)
                        }
                case .code(let value) where compactCode:
                    Text(verbatim: value).font(.system(.footnote, design: .monospaced))
                case .code(let value):
                    ScrollView(.horizontal) {
                        Text(verbatim: value).font(.system(.footnote, design: .monospaced))
                            .fixedSize(horizontal: true, vertical: false)
                            .padding(10)
                    }
                    .background(WorkspaceDesign.card, in: RoundedRectangle(cornerRadius: 8))
                case .rule:
                    WorkspaceRule()
                }
            }
        }.multilineTextAlignment(.leading).textSelection(.enabled)
    }

    private func inline(_ value: String) -> Text {
        guard var rich = try? AttributedString(markdown: value, options: .init(
            interpretedSyntax: .inlineOnlyPreservingWhitespace)) else { return Text(verbatim: value) }
        let unsupportedLinks = rich.runs.compactMap { run in
            run.link.map { ["https", "http"].contains($0.scheme?.lowercased() ?? "") ? nil : run.range } ?? nil
        }
        for range in unsupportedLinks { rich[range].link = nil }
        return Text(rich)
    }

    private var blocks: [Block] {
        var result: [Block] = []
        var paragraph: [String] = []
        var code: [String] = []
        var fence: Substring?
        func flush() {
            guard !paragraph.isEmpty else { return }
            result.append(.paragraph(paragraph.joined(separator: "\n")))
            paragraph.removeAll()
        }
        for raw in text.split(separator: "\n", omittingEmptySubsequences: false) {
            let line = raw.trimmingCharacters(in: .whitespacesAndNewlines)
            if let marker = fence {
                if line.hasPrefix(marker), line.dropFirst(marker.count).allSatisfy({ $0 == marker.first || $0.isWhitespace }) {
                    result.append(.code(code.joined(separator: "\n")))
                    code.removeAll()
                    fence = nil
                } else { code.append(String(raw)) }
                continue
            }
            let marker = line.prefix { $0 == line.first && ($0 == "`" || $0 == "~") }
            if marker.count >= 3 {
                flush()
                fence = marker
            } else if line.isEmpty {
                flush()
            } else if let match = line.range(of: #"^#{1,6} "#, options: .regularExpression) {
                flush()
                result.append(.heading(line[match].count - 1, String(line[match.upperBound...])))
            } else if line == "---" || line == "***" || line == "___" {
                flush()
                result.append(.rule)
            } else if let match = line.range(of: #"^(?:[-+*]|[0-9]{1,9}[.)]) "#, options: .regularExpression) {
                flush()
                let prefix = line[match].dropLast()
                result.append(.list(prefix.count == 1 ? "•" : String(prefix), String(line[match.upperBound...])))
            } else if line.hasPrefix("> ") {
                flush()
                result.append(.quote(String(line.dropFirst(2))))
            } else {
                paragraph.append(String(raw))
            }
        }
        flush()
        if fence != nil { result.append(.code(code.joined(separator: "\n"))) }
        return result
    }
}
