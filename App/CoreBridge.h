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
- (void)requestCancel;
@end

NS_ASSUME_NONNULL_END
