#import "CoreBridge.h"

#include "AcceptanceSuite.hpp"
#include "SharedAgent/agent_tool_call.hpp"
#include "SharedAgent/agent_turn.hpp"
#include <memory>

namespace {
std::string UTF8(NSString *value) {
    return std::string(value.UTF8String, [value lengthOfBytesUsingEncoding:NSUTF8StringEncoding]);
}

NSString *Display(const std::string& value) {
    NSData *data = [NSData dataWithBytes:value.data() length:value.size()];
    return [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding]
        ?: [[NSString alloc] initWithData:data encoding:NSISOLatin1StringEncoding];
}
}

@implementation CoreBridge {
    codex::CancelToken _cancel;
}

- (NSString *)runWithResources:(NSURL *)resources progress:(CoreProgress)progress {
    return Display(RunAcceptance(resources.fileSystemRepresentation,
                                 [NSTemporaryDirectory() fileSystemRepresentation],
                                 _cancel, [&](const std::string& stage, const std::string& line) {
        progress(Display(stage), Display(line));
    }));
}

- (NSData *)testSource:(NSString *)source resources:(NSURL *)resources progress:(CoreProgress)progress {
    NSData *utf8 = [source dataUsingEncoding:NSUTF8StringEncoding];
    if (!utf8.length) return nil;
    const std::string bytes(static_cast<const char *>(utf8.bytes), utf8.length);
    auto artifact = RunAuthoredPlugin(resources.fileSystemRepresentation,
                                      [NSTemporaryDirectory() fileSystemRepresentation], bytes,
                                      _cancel, [&](const std::string& stage, const std::string& line) {
        progress(Display(stage), Display(line));
    });
    return artifact.empty() ? nil : [NSData dataWithBytes:artifact.data() length:artifact.size()];
}

- (NSString *)runArtifact:(NSData *)wasm input:(NSData *)input {
    if (wasm.length == 0 || input.length > 64) return @"无效插件或输入超过 64 字节";
    std::vector<uint8_t> artifact(wasm.length);
    [wasm getBytes:artifact.data() length:artifact.size()];
    codex::PluginRequest request;
    request.wasm = &artifact;
    request.input = static_cast<const uint8_t *>(input.bytes);
    request.input_size = input.length;
    request.read_limit = 64;
    request.grant = true;
    request.control = {10000000ULL, 0, &_cancel};
    const auto result = codex::RunPlugin(request);
    if (result.run.status == codex::RunStatus::Cancelled) return @"已取消";
    if (result.run.status == codex::RunStatus::Ok && result.run.exit_code == 0 &&
        result.read_count == 1 && result.plugin_status >= 0 && static_cast<NSUInteger>(result.plugin_status) == input.length) {
        return [NSString stringWithFormat:@"结果：%d 字节 · 读取 1 次", result.plugin_status];
    }
    return Display("运行失败 · status=" + std::to_string(result.plugin_status) +
                   " · reads=" + std::to_string(result.read_count) + "\n" + result.run.to_json());
}

- (NSNumber *)countLinesWithArtifact:(NSData *)wasm input:(NSData *)input {
    if (wasm.length == 0 || wasm.length > 65536 || input.length > 64) return nil;
    std::vector<uint8_t> artifact(wasm.length);
    [wasm getBytes:artifact.data() length:artifact.size()];
    codex::PluginRequest request;
    request.wasm = &artifact;
    request.input = static_cast<const uint8_t *>(input.bytes);
    request.input_size = input.length;
    request.read_limit = 64;
    request.grant = true;
    request.control = {10000000ULL, 0, &_cancel};
    const auto result = codex::RunPlugin(request);
    if (result.run.status != codex::RunStatus::Ok || result.run.exit_code != 0 ||
        result.read_count != 1 || result.plugin_status < 0 ||
        static_cast<NSUInteger>(result.plugin_status) > input.length) return nil;
    return @(result.plugin_status);
}

- (void)requestCancel {
    _cancel.request();
}
@end

@implementation SharedAgentToolCall {
    std::unique_ptr<codex::agent::ToolCall> _call;
}

- (instancetype)initWithCallID:(NSString *)callID requiresApproval:(BOOL)requiresApproval {
    if ((self = [super init])) {
        _call = std::make_unique<codex::agent::ToolCall>(UTF8(callID), requiresApproval);
    }
    return self;
}

- (BOOL)awaitingApproval {
    return _call->state() == codex::agent::ToolCall::State::awaiting_approval;
}

- (BOOL)decide:(BOOL)approved { return _call->decide(approved); }

- (BOOL)begin { return _call->begin(); }

- (NSDictionary<NSString *, NSString *> *)finishWithOutput:(NSString *)output {
    auto reply = _call->finish(UTF8(output));
    if (!reply) return nil;
    return @{@"role": @"tool", @"tool_call_id": Display(reply->call_id), @"content": Display(reply->output)};
}

@end

@implementation SharedAgentTurn {
    std::unique_ptr<codex::agent::Turn> _turn;
}

- (instancetype)initWithMaxSteps:(NSNumber *)maxSteps {
    if ((self = [super init])) {
        std::optional<std::uint64_t> limit;
        if (maxSteps) limit = maxSteps.unsignedLongLongValue;
        _turn = std::make_unique<codex::agent::Turn>(limit);
    }
    return self;
}

- (NSUInteger)beginModel { return _turn->begin_model(); }

- (BOOL)acceptCallIDs:(NSArray<NSString *> *)callIDs limit:(NSUInteger)limit {
    if (callIDs.count > limit) return NO;
    std::vector<std::string> ids;
    ids.reserve(callIDs.count);
    for (NSString *callID in callIDs) ids.push_back(UTF8(callID));
    return _turn->accept_response(std::move(ids), limit);
}

- (NSNumber *)beginTool {
    auto index = _turn->begin_tool();
    return index ? @(*index) : nil;
}

- (BOOL)recordToolWithCallID:(NSString *)callID { return _turn->record_tool(UTF8(callID)); }

- (void)cancel { _turn->cancel(); }

@end
