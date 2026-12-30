import Foundation

protocol LocalModelTransport {
    var reasoningScope: String? { get }
    @MainActor func complete(messages: [[String: Any]], tools: [[String: Any]],
                             onDelta: (String) -> Void, onTool: (Int, String) -> Void) async throws -> AgentCompletion
}

extension LocalModelTransport {
    var reasoningScope: String? { nil }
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
    var reasoningContent: String? = nil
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
    private let format: LocalAPIFormat

    init(endpoint: URL, model: String, key: String, format: LocalAPIFormat) {
        self.endpoint = endpoint
        self.model = model
        self.key = key
        self.format = format
        let config = URLSessionConfiguration.ephemeral
        config.timeoutIntervalForRequest = 90
        config.timeoutIntervalForResource = 120
        self.session = URLSession(configuration: config, delegate: DirectRequests(), delegateQueue: nil)
    }

    deinit { session.invalidateAndCancel() }

    var reasoningScope: String? {
        guard format == .chat, endpoint.host == "api.deepseek.com" || model.hasPrefix("deepseek-") else { return nil }
        return endpoint.absoluteString + "|" + model
    }

    @MainActor func complete(messages: [[String: Any]], tools: [[String: Any]],
                             onDelta: (String) -> Void, onTool: (Int, String) -> Void) async throws -> AgentCompletion {
        let scope = reasoningScope
        let wireMessages = messages.compactMap { item -> [String: Any]? in
            if item["role"] as? String == "assistant", item["tool_calls"] == nil,
               (item["content"] as? String ?? "").trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
                return nil
            }
            var message = item
            let source = message.removeValue(forKey: "_reasoning_scope") as? String
            if scope == nil || source != scope { message.removeValue(forKey: "reasoning_content") }
            return message
        }
        var body: [String: Any] = [
            "model": model,
            "messages": wireMessages,
            "max_tokens": scope == nil ? 4096 : 16_384,
            "stream": true,
        ]
        if !tools.isEmpty {
            body["tools"] = tools
            if scope == nil { body["tool_choice"] = "auto" }
        }
        // Earlier versions saved tool exchanges without DeepSeek's required
        // reasoning field. Keep those histories usable in non-thinking mode.
        if scope != nil, wireMessages.contains(where: {
            $0["role"] as? String == "assistant" && $0["tool_calls"] != nil && $0["reasoning_content"] == nil
        }) {
            body["thinking"] = ["type": "disabled"]
        }
        if format == .anthropic {
            body.removeValue(forKey: "tool_choice")
            body["messages"] = try AnthropicMessages.encode(messages)
            body["system"] = messages.filter { $0["role"] as? String == "system" }
                .compactMap { $0["content"] as? String }.joined(separator: "\n\n")
            body["tools"] = tools.isEmpty ? nil : AnthropicMessages.tools(tools)
        }
        let data = try JSONSerialization.data(withJSONObject: body, options: [])
        var request = URLRequest(url: endpoint)
        request.httpMethod = "POST"
        request.setValue("application/json", forHTTPHeaderField: "Content-Type")
        request.setValue("text/event-stream, application/json", forHTTPHeaderField: "Accept")
        format.authenticate(&request, key: key)
        request.httpBody = data
        request.timeoutInterval = 120

        do {
            let (bytes, response) = try await session.bytes(for: request)
            guard let http = response as? HTTPURLResponse else {
                throw AgentAPIError.invalidResponse("non-HTTP response")
            }
            guard (200..<300).contains(http.statusCode) else {
                var data = Data()
                for try await byte in bytes {
                    guard data.count < 8192 else { break }
                    data.append(byte)
                }
                let detail = Self.safeHTTPError(data, status: http.statusCode)
                throw AgentAPIError.http(status: http.statusCode, detail: detail)
            }
            if http.mimeType?.lowercased() == "text/event-stream" {
                if format == .anthropic {
                    return try await AnthropicMessages.read(bytes, status: http.statusCode, onDelta: onDelta, onTool: onTool)
                }
                return try await Self.readStream(bytes, status: http.statusCode, onDelta: onDelta, onTool: onTool)
            }
            var data = Data()
            for try await byte in bytes {
                guard data.count < 2_097_152 else { throw AgentAPIError.invalidResponse("response too large") }
                data.append(byte)
            }
            if format == .anthropic {
                let root = try JSONSerialization.jsonObject(with: data) as? [String: Any] ?? [:]
                return try AnthropicMessages.completion(root, status: http.statusCode)
            }
            return try Self.parseResponse(data, status: http.statusCode)
        } catch {
            if Task.isCancelled || (error as NSError).code == NSURLErrorCancelled { throw CancellationError() }
            if let error = error as? AgentAPIError { throw error }
            throw AgentAPIError.transport(redacted(error.localizedDescription))
        }
    }

    private static func safeHTTPError(_ data: Data, status: Int) -> String {
        let response = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any]
        let error = response?["error"] as? [String: Any]
        let message = (error?["message"] as? String ?? "").lowercased()
        if message.contains("reasoning_content") {
            return "The provider rejected missing or incompatible reasoning history."
        }
        if message.contains("tool_call_id") || message.contains("tool call id") {
            return "The provider rejected the tool call/result history."
        }
        if message.contains("context") && (message.contains("length") || message.contains("maximum")) {
            return "The provider rejected the conversation because it exceeds its context limit."
        }
        switch status {
        case 401: return "The provider rejected the credentials."
        case 403: return "The account cannot access this endpoint or model."
        case 404: return "Check the provider URL and model ID."
        case 402: return "Check the account balance or billing setup."
        case 429: return "The provider rate limit or quota was reached."
        case 500...599: return "The provider returned a server error."
        default: return "The provider rejected the request."
        }
    }

    private static func parseResponse(_ responseData: Data, status: Int) throws -> AgentCompletion {
        guard let root = try? JSONSerialization.jsonObject(with: responseData) as? [String: Any] else {
            throw AgentAPIError.invalidResponse("response is not a JSON object")
        }
        if root["error"] != nil { throw AgentAPIError.invalidResponse("The provider returned an error.") }
        guard let choices = root["choices"] as? [[String: Any]],
              let choice = choices.first, let message = choice["message"] as? [String: Any] else {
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
        try validateChatCompletion(finish: choice["finish_reason"] as? String, content: content,
                                   hasTools: !calls.isEmpty, streamed: false)
        return AgentCompletion(
            content: content,
            toolCalls: calls,
            httpStatus: status,
            requestID: root["id"] as? String,
            reasoningContent: message["reasoning_content"] as? String
        )
    }

    private struct PartialCall {
        var id = ""
        var name = ""
        var arguments = ""
    }

    private static func readStream(_ bytes: URLSession.AsyncBytes, status: Int,
                                   onDelta: (String) -> Void, onTool: (Int, String) -> Void) async throws -> AgentCompletion {
        var text = ""
        var reasoning: String?
        var calls: [Int: PartialCall] = [:]
        var finish: String?
        var id: String?
        for try await line in bytes.lines {
            guard let payload = ModelSSE.payload(line) else { continue }
            if payload == "[DONE]" { break }
            let event = try ModelSSE.object(payload)
            guard event["error"] == nil else { throw AgentAPIError.invalidResponse("The provider returned an error.") }
            if let responseID = event["id"] as? String { id = responseID }
            guard let choice = (event["choices"] as? [[String: Any]])?.first else { continue }
            if let reason = choice["finish_reason"] as? String { finish = reason }
            guard let delta = choice["delta"] as? [String: Any] else { continue }
            if let part = delta["reasoning_content"] as? String {
                if reasoning == nil { reasoning = "" }
                reasoning?.append(part)
            }
            if let part = delta["content"] as? String, !part.isEmpty {
                text += part
                onDelta(part)
            }
            for fragment in delta["tool_calls"] as? [[String: Any]] ?? [] {
                guard let index = fragment["index"] as? Int, (0..<8).contains(index) else {
                    throw AgentAPIError.invalidResponse("invalid streamed tool index")
                }
                if let id = fragment["id"] as? String { calls[index, default: PartialCall()].id += id }
                if let function = fragment["function"] as? [String: Any] {
                    if let name = function["name"] as? String, !name.isEmpty {
                        calls[index, default: PartialCall()].name += name
                        onTool(index, calls[index, default: PartialCall()].name)
                    }
                    calls[index, default: PartialCall()].arguments += function["arguments"] as? String ?? ""
                }
            }
        }
        try validateChatCompletion(finish: finish, content: text, hasTools: !calls.isEmpty, streamed: true)
        let tools = try calls.keys.sorted().map { index -> AgentToolCall in
            guard let call = calls[index], !call.id.isEmpty, !call.name.isEmpty else {
                throw AgentAPIError.invalidResponse("incomplete streamed tool call")
            }
            return AgentToolCall(id: call.id, name: call.name, arguments: call.arguments)
        }
        return AgentCompletion(content: text.isEmpty ? nil : text, toolCalls: tools,
                               httpStatus: status, requestID: id, reasoningContent: reasoning)
    }

    private static func validateChatCompletion(finish: String?, content: String?, hasTools: Bool,
                                               streamed: Bool) throws {
        switch finish {
        case "length":
            throw AgentAPIError.invalidResponse("The model reached its output limit before completing the reply.")
        case "content_filter":
            throw AgentAPIError.invalidResponse("The provider filtered the reply.")
        case "tool_calls" where hasTools, "stop" where !hasTools:
            break
        case nil where !streamed:
            break
        default:
            throw AgentAPIError.invalidResponse("The provider did not finish a valid reply.")
        }
        if !hasTools && (content ?? "").trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            throw AgentAPIError.invalidResponse("The model ended the turn without a reply or tool call.")
        }
    }

    private func redacted(_ text: String) -> String {
        var value = text.replacingOccurrences(of: key, with: "[REDACTED]")
        if let range = value.range(of: "Bearer ", options: .caseInsensitive) {
            value = String(value[..<range.lowerBound]) + "Bearer [REDACTED]"
        }
        return value
    }
}

enum ModelSSE {
    static func payload(_ line: String) -> String? {
        guard line.hasPrefix("data:") else { return nil }
        let data = line.dropFirst(5).trimmingCharacters(in: .whitespaces)
        return data.isEmpty ? nil : data
    }

    static func object(_ payload: String) throws -> [String: Any] {
        guard let event = try? JSONSerialization.jsonObject(with: Data(payload.utf8)) as? [String: Any] else {
            throw AgentAPIError.invalidResponse("invalid stream event")
        }
        return event
    }
}


private enum AnthropicMessages {
    private typealias Object = [String: Any]
    private static let invalid = AgentAPIError.invalidResponse("Incomplete or invalid Anthropic message.")

    static func tools(_ definitions: [[String: Any]]) -> [[String: Any]] {
        definitions.compactMap { definition in
            guard let function = definition["function"] as? Object,
                  let name = function["name"], let schema = function["parameters"] else { return nil }
            return ["name": name, "description": function["description"] ?? "", "input_schema": schema]
        }
    }

    static func encode(_ messages: [[String: Any]]) throws -> [[String: Any]] {
        var result: [[String: Any]] = []
        for message in messages {
            let role = message["role"] as? String
            var blocks: [Object] = []
            if role == "tool", let id = message["tool_call_id"], let content = message["content"] {
                blocks.append(["type": "tool_result", "tool_use_id": id, "content": content])
            } else if role == "assistant" || role == "user" {
                if let text = message["content"] as? String, !text.isEmpty {
                    blocks.append(["type": "text", "text": text])
                }
                for call in message["tool_calls"] as? [Object] ?? [] {
                    guard let id = call["id"], let fn = call["function"] as? Object,
                          let name = fn["name"], let raw = fn["arguments"] as? String else { throw invalid }
                    let input = try JSONSerialization.jsonObject(with: Data(raw.utf8)) as? Object
                    guard let input else { throw invalid }
                    blocks.append(["type": "tool_use", "id": id, "name": name, "input": input])
                }
            }
            guard !blocks.isEmpty else { continue }
            let wireRole = role == "assistant" ? "assistant" : "user"
            if let last = result.indices.last, result[last]["role"] as? String == wireRole,
               let prior = result[last]["content"] as? [Object] {
                result[last]["content"] = prior + blocks
            } else {
                result.append(["role": wireRole, "content": blocks])
            }
        }
        return result
    }

    static func completion(_ payload: [String: Any], status: Int) throws -> AgentCompletion {
        guard let blocks = payload["content"] as? [Object], let stop = payload["stop_reason"] as? String else {
            throw invalid
        }
        let text = blocks.filter { $0["type"] as? String == "text" }
            .compactMap { $0["text"] as? String }.joined()
        let calls = try blocks.filter { $0["type"] as? String == "tool_use" }.map { block -> AgentToolCall in
            guard stop == "tool_use", let id = block["id"] as? String, !id.isEmpty,
                  let name = block["name"] as? String, !name.isEmpty, let input = block["input"] as? Object else {
                throw invalid
            }
            let data = try JSONSerialization.data(withJSONObject: input)
            return AgentToolCall(id: id, name: name, arguments: String(decoding: data, as: UTF8.self))
        }
        guard !text.isEmpty || !calls.isEmpty else { throw invalid }
        return AgentCompletion(content: text.isEmpty ? nil : text, toolCalls: calls,
                               httpStatus: status, requestID: payload["id"] as? String)
    }

    static func read(_ bytes: URLSession.AsyncBytes, status: Int,
                     onDelta: (String) -> Void, onTool: (Int, String) -> Void) async throws -> AgentCompletion {
        var blocks: [Int: Object] = [:]
        var arguments: [Int: String] = [:]
        var ended = Set<Int>()
        var stop: String?
        var id: String?
        for try await line in bytes.lines {
            guard let raw = ModelSSE.payload(line) else { continue }
            let event = try ModelSSE.object(raw)
            let index = event["index"] as? Int ?? -1
            switch event["type"] as? String {
            case "message_start":
                id = (event["message"] as? Object)?["id"] as? String
            case "content_block_start":
                guard index >= 0, blocks[index] == nil, let block = event["content_block"] as? Object else { throw invalid }
                blocks[index] = block
                if block["type"] as? String == "tool_use", let name = block["name"] as? String { onTool(index, name) }
                if block["type"] as? String == "text", let text = block["text"] as? String, !text.isEmpty { onDelta(text) }
            case "content_block_delta":
                guard var block = blocks[index], !ended.contains(index), let delta = event["delta"] as? Object else { throw invalid }
                if delta["type"] as? String == "text_delta", let text = delta["text"] as? String {
                    block["text"] = (block["text"] as? String ?? "") + text
                    blocks[index] = block
                    onDelta(text)
                } else if delta["type"] as? String == "input_json_delta", let json = delta["partial_json"] as? String {
                    arguments[index, default: ""] += json
                    guard arguments[index, default: ""].utf8.count <= 131_072 else { throw invalid }
                }
            case "content_block_stop":
                guard var block = blocks[index], ended.insert(index).inserted else { throw invalid }
                if let json = arguments[index], !json.isEmpty {
                    guard let input = try JSONSerialization.jsonObject(with: Data(json.utf8)) as? Object else { throw invalid }
                    block["input"] = input
                    blocks[index] = block
                }
            case "message_delta":
                stop = (event["delta"] as? Object)?["stop_reason"] as? String
            case "message_stop":
                guard ended.count == blocks.count, let stop else { throw invalid }
                return try completion(["content": blocks.keys.sorted().compactMap { blocks[$0] },
                                       "stop_reason": stop, "id": id as Any? ?? NSNull()], status: status)
            case "error": throw invalid
            default: break
            }
        }
        throw invalid
    }
}
