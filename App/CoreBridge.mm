#import "CoreBridge.h"

#include "AcceptanceSuite.hpp"

namespace {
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

- (void)requestCancel {
    _cancel.request();
}
@end
