#pragma once

#import <Foundation/Foundation.h>

// Run on a worker with the host-selected URL, not a reconstructed display path.
FOUNDATION_EXPORT NSData* _Nullable DeskReadDocumentSnapshot(NSURL* _Nonnull url, NSUInteger limit);
