#pragma once
#ifdef __OBJC__
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#ifndef NM_HAS_MTL_SPARSE_TIER
typedef NS_ENUM(NSInteger, MTLBufferSparseTier) {
    MTLBufferSparseTierNone = 0,
};
typedef NS_ENUM(NSInteger, MTLTextureSparseTier) {
    MTLTextureSparseTierNone = 0,
};
#endif
#ifndef NM_HAS_MTL_FORWARD_PROGRESS_USAGE
typedef NS_ENUM(NSUInteger, MTLForwardProgressUsage) {
    MTLForwardProgressUsageNone = 0,
};
#endif
#ifndef NM_HAS_MTL_FUNCTION_REFLECTION
@interface MTLFunctionReflection : NSObject
@property (readonly) NSArray<id<MTLBinding>> *bindings;
@end
#endif

#ifdef __cplusplus
extern "C" void nativeMaliLogLine(const char *msg);
#else
extern void nativeMaliLogLine(const char *msg);
#endif
#endif
