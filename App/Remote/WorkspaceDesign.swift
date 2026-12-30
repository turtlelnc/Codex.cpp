import SwiftUI

enum WorkspaceDesign {
    static let paper = Color(red: 246/255, green: 244/255, blue: 237/255)
    static let ink = Color(red: 36/255, green: 35/255, blue: 30/255)
    static let muted = Color(red: 111/255, green: 108/255, blue: 98/255)
    static let rule = Color(red: 220/255, green: 216/255, blue: 205/255)
    static let soft = Color(red: 237/255, green: 233/255, blue: 223/255)
    static let card = Color(red: 1, green: 254/255, blue: 250/255)
    static let accent = Color(red: 168/255, green: 78/255, blue: 54/255)
    static let selected = Color(red: 242/255, green: 226/255, blue: 218/255)
    static let deletion = Color(red: 245/255, green: 227/255, blue: 223/255)
    static let addition = Color(red: 227/255, green: 237/255, blue: 225/255)
    static let green = Color(red: 55/255, green: 107/255, blue: 80/255)
    static let red = Color(red: 163/255, green: 60/255, blue: 54/255)

    static func text(_ size: CGFloat, weight: Font.Weight = .regular) -> Font {
        let face = (weight == .semibold || weight == .bold) ? "Inter-SemiBold" : weight == .medium ? "Inter-Medium" : "Inter-Regular"
        return .custom(face, size: size, relativeTo: size < 14 ? .caption : .body)
    }

    static func heading(_ size: CGFloat = 30) -> Font { .custom("Lora-Regular", size: size, relativeTo: .title) }
}

struct WorkspaceIcon: View {
    let name: String
    var size: CGFloat = 20

    var body: some View {
        (name == "Settings" ? Image(systemName: "gearshape") : Image("Figma" + name))
            .resizable()
            .renderingMode(.template)
            .scaledToFit()
            .frame(width: size, height: size)
            .accessibilityHidden(true)
    }
}

struct WorkspaceHeader<Trailing: View>: View {
    let title: String
    var subtitle = ""
    var backIcon = "Back"
    var back: (() -> Void)?
    @ViewBuilder var trailing: Trailing

    var body: some View {
        VStack(spacing: 0) {
            HStack(spacing: 10) {
                if let back {
                    Button(action: back) { WorkspaceIcon(name: backIcon).frame(width: 34, height: 44) }
                        .buttonStyle(.plain)
                        .accessibilityLabel(backIcon == "Menu" ? "Projects and sessions" : "Back")
                }
                VStack(alignment: .leading, spacing: 2) {
                    Text(title).font(WorkspaceDesign.text(19, weight: .semibold)).lineLimit(1)
                    if !subtitle.isEmpty {
                        Text(subtitle).font(WorkspaceDesign.text(12)).foregroundStyle(WorkspaceDesign.muted).lineLimit(1)
                    }
                }
                Spacer()
                trailing
            }
            .padding(.horizontal, 16)
            .frame(minHeight: 63)
            WorkspaceRule()
        }
    }
}

struct WorkspaceRule: View {
    var body: some View { Rectangle().fill(WorkspaceDesign.rule).frame(height: 1) }
}

struct WorkspaceCaption: View {
    let title: String
    var body: some View {
        Text(title).font(WorkspaceDesign.text(11, weight: .semibold))
            .foregroundStyle(WorkspaceDesign.muted)
            .textCase(.uppercase)
            .accessibilityAddTraits(.isHeader)
    }
}

struct WorkspaceActionStyle: ButtonStyle {
    var prominent = false

    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .font(WorkspaceDesign.text(15, weight: .semibold))
            .frame(maxWidth: .infinity, minHeight: 46)
            .foregroundStyle(prominent ? .white : WorkspaceDesign.ink)
            .background(prominent ? WorkspaceDesign.accent : WorkspaceDesign.card,
                        in: RoundedRectangle(cornerRadius: 11))
            .overlay {
                RoundedRectangle(cornerRadius: 11).strokeBorder(WorkspaceDesign.rule,
                                                                lineWidth: prominent ? 0 : 1)
            }
            .opacity(configuration.isPressed ? 0.76 : 1)
    }
}

struct WorkspaceSearch: View {
    let prompt: String
    @Binding var query: String

    var body: some View {
        HStack(spacing: 10) {
            WorkspaceIcon(name: "Search", size: 18)
            TextField(prompt, text: $query)
                .font(WorkspaceDesign.text(15))
                .autocorrectionDisabled()
        }
        .padding(.horizontal, 13)
        .frame(minHeight: 44)
        .background(WorkspaceDesign.card, in: RoundedRectangle(cornerRadius: 10))
        .overlay { RoundedRectangle(cornerRadius: 10).strokeBorder(WorkspaceDesign.rule) }
    }
}

struct ConversationToolRow: View {
    let id: String
    let title: String
    let summary: String
    let details: String?
    var failed = false
    var loadDetails: (() async throws -> String)? = nil
    @State private var expanded = false
    @State private var fullDetails: String?

    var body: some View {
        DisclosureGroup(isExpanded: $expanded) {
            Text(verbatim: fullDetails ?? details ?? "Waiting for tool output")
                .font(.system(.caption, design: .monospaced))
                .textSelection(.enabled)
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(.vertical, 6)
        } label: {
            HStack(spacing: 6) {
                Image(systemName: "terminal").font(.caption2)
                Text(title).font(WorkspaceDesign.text(13, weight: .medium))
                Text(summary).font(WorkspaceDesign.text(12)).lineLimit(1)
            }
            .foregroundStyle(failed ? WorkspaceDesign.red : WorkspaceDesign.muted)
        }
        .padding(.horizontal, 11)
        .padding(.vertical, 7)
        .background(WorkspaceDesign.card, in: RoundedRectangle(cornerRadius: 8))
        .overlay {
            RoundedRectangle(cornerRadius: 8)
                .strokeBorder(WorkspaceDesign.rule, lineWidth: 1)
                .allowsHitTesting(false)
        }
        .accessibilityIdentifier(id)
        .task(id: expanded) {
            guard expanded, let loadDetails else { return }
            do {
                let result = try await loadDetails()
                if !Task.isCancelled { fullDetails = result }
            } catch {
                if !Task.isCancelled && details == nil { fullDetails = error.localizedDescription }
            }
        }
        .onChange(of: details) { _, _ in fullDetails = nil }
    }
}
