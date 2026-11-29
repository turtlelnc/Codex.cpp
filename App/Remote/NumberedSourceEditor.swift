import SwiftUI
import UIKit

struct NumberedSourceEditor: UIViewRepresentable {
    @Binding var text: String
    @Binding var position: String

    func makeUIView(context: Context) -> SourceEditorView {
        let view = SourceEditorView()
        view.editor.text = text
        view.editor.delegate = context.coordinator
        view.gutter.updateLineStarts(in: text)
        return view
    }

    func updateUIView(_ view: SourceEditorView, context: Context) {
        context.coordinator.parent = self
        if view.editor.text != text {
            view.editor.text = text
            view.gutter.updateLineStarts(in: text)
        }
        view.gutter.setNeedsDisplay()
    }

    func makeCoordinator() -> Coordinator { Coordinator(parent: self) }

    final class Coordinator: NSObject, UITextViewDelegate {
        var parent: NumberedSourceEditor
        init(parent: NumberedSourceEditor) { self.parent = parent }

        private func gutter(for view: UIView) -> LineGutter? {
            (view.superview as? SourceEditorView)?.gutter
        }

        func textViewDidChange(_ view: UITextView) {
            parent.text = view.text
            gutter(for: view)?.updateLineStarts(in: view.text)
            textViewDidChangeSelection(view)
        }

        func textViewDidChangeSelection(_ view: UITextView) {
            guard let gutter = gutter(for: view), view.selectedRange.location != NSNotFound else { return }
            let line = gutter.line(at: view.selectedRange.location)
            let column = view.selectedRange.location - gutter.starts[line] + 1
            let position = "Ln \(line + 1), Col \(column)"
            if parent.position != position { parent.position = position }
        }

        func scrollViewDidScroll(_ scrollView: UIScrollView) { gutter(for: scrollView)?.setNeedsDisplay() }
    }
}

final class SourceEditorView: UIView {
    let editor = UITextView(usingTextLayoutManager: false)
    lazy var gutter = LineGutter(editor: editor)

    init() {
        super.init(frame: .zero)
        editor.font = .monospacedSystemFont(ofSize: 13, weight: .regular)
        editor.backgroundColor = UIColor(WorkspaceDesign.card)
        editor.textColor = UIColor(WorkspaceDesign.ink)
        editor.textContainerInset = UIEdgeInsets(top: 10, left: 5, bottom: 14, right: 8)
        editor.autocorrectionType = .no
        editor.autocapitalizationType = .none
        editor.smartQuotesType = .no
        editor.smartDashesType = .no
        editor.spellCheckingType = .no
        editor.accessibilityIdentifier = "workspace-source-editor"
        gutter.isAccessibilityElement = false
        gutter.backgroundColor = UIColor(WorkspaceDesign.soft)
        addSubview(gutter)
        addSubview(editor)
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) { fatalError() }

    override func layoutSubviews() {
        super.layoutSubviews()
        gutter.frame = CGRect(x: 0, y: 0, width: 38, height: bounds.height)
        editor.frame = CGRect(x: 38, y: 0, width: max(0, bounds.width - 38), height: bounds.height)
        gutter.setNeedsDisplay()
    }
}

final class LineGutter: UIView {
    weak var editor: UITextView?
    private(set) var starts = [0]

    init(editor: UITextView) {
        self.editor = editor
        super.init(frame: .zero)
        contentMode = .redraw
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) { fatalError() }

    func updateLineStarts(in text: String) {
        starts = [0]
        for (index, codeUnit) in text.utf16.enumerated() where codeUnit == 10 {
            starts.append(index + 1)
        }
        setNeedsDisplay()
    }

    func line(at location: Int) -> Int {
        var low = 0
        var high = starts.count
        while low + 1 < high {
            let middle = (low + high) / 2
            if starts[middle] <= location { low = middle } else { high = middle }
        }
        return low
    }

    override func draw(_ rect: CGRect) {
        guard let editor else { return }
        let manager = editor.layoutManager
        let offset = editor.textContainerInset.top - editor.contentOffset.y
        let visible = CGRect(x: 0, y: -offset, width: editor.bounds.width, height: bounds.height)
        let glyphs = manager.glyphRange(forBoundingRect: visible, in: editor.textContainer)
        let attributes: [NSAttributedString.Key: Any] = [
            .font: UIFont.monospacedSystemFont(ofSize: 11, weight: .regular),
            .foregroundColor: UIColor(WorkspaceDesign.muted)
        ]
        if glyphs.length == 0, starts.count == 1 {
            ("1" as NSString).draw(at: CGPoint(x: 18, y: max(0, offset)), withAttributes: attributes)
            return
        }
        manager.enumerateLineFragments(forGlyphRange: glyphs) { fragment, _, _, range, _ in
            let location = manager.characterIndexForGlyph(at: range.location)
            let line = self.line(at: location)
            guard self.starts[line] == location else { return }
            let label = String(line + 1) as NSString
            let labelWidth = label.size(withAttributes: attributes).width
            label.draw(at: CGPoint(x: max(1, 30 - labelWidth), y: fragment.minY + offset + 2),
                       withAttributes: attributes)
        }
    }
}
