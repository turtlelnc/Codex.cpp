import SwiftUI
import WebKit

struct MathMarkdownView: UIViewRepresentable {
    let text: String
    let user: Bool
    @Binding var height: CGFloat

    static func containsMath(_ text: String) -> Bool {
        text.range(of: #"(?<!\\)\$\$[\s\S]+?\$\$|(?<![\\$])\$[^\s$\n](?:[^$\n]*?[^\s$\n])?\$(?![0-9$])|\\\([\s\S]+?\\\)|\\\[[\s\S]+?\\\]"#,
                   options: .regularExpression) != nil
    }

    func makeCoordinator() -> Coordinator { Coordinator(height: $height) }

    func makeUIView(context: Context) -> WKWebView {
        let configuration = WKWebViewConfiguration()
        configuration.websiteDataStore = .nonPersistent()
        configuration.userContentController.add(context.coordinator, name: "chatHeight")
        configuration.userContentController.add(context.coordinator, name: "chatCopyCode")
        let web = WKWebView(frame: .zero, configuration: configuration)
        web.accessibilityIdentifier = "chat-math-message"
        web.isOpaque = false
        web.backgroundColor = .clear
        web.scrollView.backgroundColor = .clear
        web.scrollView.isScrollEnabled = false
        web.navigationDelegate = context.coordinator
        if let page = Bundle.main.url(forResource: "index", withExtension: "html", subdirectory: "ChatMathAssets") {
            web.loadFileURL(page, allowingReadAccessTo: page.deletingLastPathComponent())
        }
        return web
    }

    func updateUIView(_ web: WKWebView, context: Context) {
        let coordinator = context.coordinator
        coordinator.height = $height
        guard coordinator.text != text || coordinator.user != user else { return }
        coordinator.text = text
        coordinator.user = user
        coordinator.render(web)
    }

    static func dismantleUIView(_ web: WKWebView, coordinator: Coordinator) {
        web.configuration.userContentController.removeScriptMessageHandler(forName: "chatHeight")
        web.configuration.userContentController.removeScriptMessageHandler(forName: "chatCopyCode")
        web.navigationDelegate = nil
    }

    final class Coordinator: NSObject, WKNavigationDelegate, WKScriptMessageHandler {
        var height: Binding<CGFloat>
        var text = ""
        var user = false
        private var loaded = false

        init(height: Binding<CGFloat>) { self.height = height }

        func render(_ web: WKWebView) {
            guard loaded else { return }
            web.callAsyncJavaScript("renderChatMessage(source, user)", arguments: ["source": text, "user": user],
                                   in: nil, in: .page, completionHandler: nil)
        }

        func webView(_ webView: WKWebView, didFinish navigation: WKNavigation!) {
            loaded = true
            render(webView)
        }

        func userContentController(_ userContentController: WKUserContentController, didReceive message: WKScriptMessage) {
            guard message.frameInfo.isMainFrame, message.frameInfo.request.url?.isFileURL == true else { return }
            if message.name == "chatCopyCode" {
                guard let code = message.body as? String else { return }
                UIPasteboard.general.string = code
                return
            }
            guard message.name == "chatHeight" else { return }
            guard let value = message.body as? NSNumber, value.doubleValue.isFinite, value.doubleValue > 0 else { return }
            let measured = max(20, ceil(value.doubleValue))
            if height.wrappedValue != measured { height.wrappedValue = measured }
        }

        func webViewWebContentProcessDidTerminate(_ webView: WKWebView) {
            loaded = false
            height.wrappedValue = 0
            webView.reload()
        }

        func webView(_ webView: WKWebView, decidePolicyFor navigationAction: WKNavigationAction,
                     decisionHandler: @escaping (WKNavigationActionPolicy) -> Void) {
            guard let url = navigationAction.request.url else { decisionHandler(.cancel); return }
            if url.isFileURL && navigationAction.navigationType == .other {
                decisionHandler(.allow)
            } else {
                decisionHandler(.cancel)
                if navigationAction.navigationType == .linkActivated,
                   ["https", "http"].contains(url.scheme ?? "") {
                    UIApplication.shared.open(url)
                }
            }
        }
    }
}
