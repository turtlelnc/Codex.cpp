import Foundation

protocol LocalModelTransport {
    func complete(messages: [[String: Any]], tools: [[String: Any]]) async throws -> AgentCompletion
}

struct AgentToolCall: Codable {
    let id: String
    let name: String
    let arguments: String
}

struct AgentCompletion {
    let content: String?
    let toolCalls: [AgentToolCall]
    let httpStatus: Int
    let requestID: String?
}

enum AgentAPIError: LocalizedError {
    case http(status: Int, detail: String)
    case transport(String)
    case invalidResponse(String)

    var errorDescription: String? {
        switch self {
        case .http(let status, let detail): return "Model HTTP \(status): \(detail)"
        case .transport(let detail): return "Model transport error: \(detail)"
        case .invalidResponse(let detail): return "invalid model response: \(detail)"
        }
    }
}

/// Only the native client receives the model credential.
final class LocalModelClient: LocalModelTransport {
    let endpoint: URL
    let model: String
    private let key: String
    private let session: URLSession

    init(endpoint: URL, model: String, key: String) {
        self.endpoint = endpoint
        self.model = model
        self.key = key
        let config = URLSessionConfiguration.ephemeral
        config.timeoutIntervalForRequest = 90
        config.timeoutIntervalForResource = 120
        self.session = URLSession(configuration: config, delegate: DirectRequests(), delegateQueue: nil)
    }

    deinit { session.invalidateAndCancel() }

    func complete(messages: [[String: Any]], tools: [[String: Any]]) async throws -> AgentCompletion {
        var body: [String: Any] = [
            "model": model,
            "messages": messages,
            "max_tokens": 4096,
        ]
        if !tools.isEmpty {
            body["tools"] = tools
            body["tool_choice"] = "auto"
        }
        let data = try JSONSerialization.data(withJSONObject: body, options: [])
        var request = URLRequest(url: endpoint)
        request.httpMethod = "POST"
        request.setValue("application/json", forHTTPHeaderField: "Content-Type")
        if !key.isEmpty { request.setValue("Bearer \(key)", forHTTPHeaderField: "Authorization") }
        request.httpBody = data
        request.timeoutInterval = 120

        let (responseData, response): (Data, URLResponse)
        do {
            (responseData, response) = try await session.data(for: request)
        } catch {
            if Task.isCancelled || (error as NSError).code == NSURLErrorCancelled {
                throw CancellationError()
            }
            throw AgentAPIError.transport(redacted(error.localizedDescription))
        }
        guard let http = response as? HTTPURLResponse else {
            throw AgentAPIError.invalidResponse("non-HTTP response")
        }
        guard (200..<300).contains(http.statusCode) else {
            throw AgentAPIError.http(status: http.statusCode, detail: "The model request failed.")
        }
        guard let root = try? JSONSerialization.jsonObject(with: responseData) as? [String: Any] else {
            throw AgentAPIError.invalidResponse("response is not a JSON object")
        }
        if root["error"] != nil { throw AgentAPIError.invalidResponse("The provider returned an error.") }
        guard let choices = root["choices"] as? [[String: Any]],
              let message = choices.first?["message"] as? [String: Any] else {
            throw AgentAPIError.invalidResponse("missing choices[0].message")
        }
        let content = message["content"] as? String
        var calls: [AgentToolCall] = []
        if let rawCalls = message["tool_calls"] as? [[String: Any]] {
            for raw in rawCalls {
                guard let id = raw["id"] as? String,
                      let function = raw["function"] as? [String: Any],
                      let name = function["name"] as? String,
                      let arguments = function["arguments"] as? String else { continue }
                calls.append(AgentToolCall(id: id, name: name, arguments: arguments))
            }
        }
        return AgentCompletion(
            content: content,
            toolCalls: calls,
            httpStatus: http.statusCode,
            requestID: root["id"] as? String
        )
    }

    private func redacted(_ text: String) -> String {
        var value = text.replacingOccurrences(of: key, with: "[REDACTED]")
        if let range = value.range(of: "Bearer ", options: .caseInsensitive) {
            value = String(value[..<range.lowerBound]) + "Bearer [REDACTED]"
        }
        return value
    }
}
