#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

typedef void (^CoreProgress)(NSString *stage, NSString *line);

// Single-use session. Run on a worker. requestCancel may run concurrently.
@interface CoreBridge : NSObject
- (NSString *)runWithResources:(NSURL *)resources
                      progress:(CoreProgress)progress NS_SWIFT_NAME(run(resources:progress:));
- (nullable NSData *)testSource:(NSString *)source
                        resources:(NSURL *)resources
                         progress:(CoreProgress)progress NS_SWIFT_NAME(test(source:resources:progress:));
- (NSString *)runArtifact:(NSData *)wasm input:(NSData *)input
    NS_SWIFT_NAME(run(artifact:input:));
- (nullable NSNumber *)countLinesWithArtifact:(NSData *)wasm input:(NSData *)input
    NS_SWIFT_NAME(countLines(artifact:input:));
- (void)requestCancel;
@end

@interface SharedAgentToolCall : NSObject
- (instancetype)init NS_UNAVAILABLE;
- (instancetype)initWithCallID:(NSString *)callID requiresApproval:(BOOL)requiresApproval
    NS_SWIFT_NAME(init(callID:requiresApproval:));
@property(nonatomic, readonly) BOOL awaitingApproval;
- (BOOL)decide:(BOOL)approved;
- (BOOL)begin;
- (nullable NSDictionary<NSString *, NSString *> *)finishWithOutput:(NSString *)output
    NS_SWIFT_NAME(finish(output:));
@end

@interface SharedAgentTurn : NSObject
- (instancetype)init NS_UNAVAILABLE;
- (instancetype)initWithMaxSteps:(nullable NSNumber *)maxSteps NS_SWIFT_NAME(init(maxSteps:));
- (NSUInteger)beginModel;
- (BOOL)acceptCallIDs:(NSArray<NSString *> *)callIDs limit:(NSUInteger)limit
    NS_SWIFT_NAME(accept(callIDs:limit:));
- (nullable NSNumber *)beginTool;
- (BOOL)recordToolWithCallID:(NSString *)callID NS_SWIFT_NAME(recordTool(callID:));
- (void)cancel;
@end

NS_ASSUME_NONNULL_END
