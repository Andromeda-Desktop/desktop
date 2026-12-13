#import "DocumentProbe.h"
#import <ImageIO/ImageIO.h>
#import <PDFKit/PDFKit.h>
#include <dirent.h>
#include <errno.h>
#include <pwd.h>
#include <stdlib.h>
#include <unistd.h>

static const size_t maxInput = 512 * 1024;
static const size_t maxSide = 512;

@interface Worker : NSObject <NSXPCListenerDelegate, DocumentProbe>
@end

@implementation Worker

- (BOOL)listener:(NSXPCListener *)listener shouldAcceptNewConnection:(NSXPCConnection *)client {
    client.exportedInterface = [NSXPCInterface interfaceWithProtocol:@protocol(DocumentProbe)];
    client.exportedObject = self;
    [client resume];
    return YES;
}

- (void)searchPDF:(NSData *)bytes
          forText:(NSString *)query
            reply:(void (^)(NSInteger, NSString *, double, double, double, double))reply {
    @autoreleasepool {
        if (!bytes.length || bytes.length > maxInput || !query.length || query.length > 128) {
            reply(-1, @"", 0, 0, 0, 0);
            return;
        }
        PDFDocument *document = [[PDFDocument alloc] initWithData:bytes];
        if (!document || document.isLocked || document.pageCount > 4) {
            reply(-1, @"", 0, 0, 0, 0);
            return;
        }
        PDFSelection *match = [document findString:query fromSelection:nil withOptions:0];
        PDFPage *page = match.pages.firstObject;
        if (!page || match.pages.count != 1 || ![match.string isEqualToString:query]) {
            reply(-1, @"", 0, 0, 0, 0);
            return;
        }
        CGRect crop = [page boundsForBox:kPDFDisplayBoxCropBox];
        CGRect box = [match boundsForPage:page];
        if (page.rotation != 0 || CGRectIsEmpty(box) || !CGRectContainsRect(crop, box)) {
            reply(-1, @"", 0, 0, 0, 0);
            return;
        }
        reply((NSInteger)[document indexForPage:page], match.string,
              CGRectGetMinX(box) - CGRectGetMinX(crop), CGRectGetMaxY(crop) - CGRectGetMaxY(box),
              box.size.width, box.size.height);
    }
}

- (void)decodePNG:(NSData *)bytes reply:(void (^)(NSInteger, NSInteger, NSData *))reply {
    @autoreleasepool {
        CGImageSourceRef source = bytes.length && bytes.length <= maxInput
            ? CGImageSourceCreateWithData((__bridge CFDataRef)bytes, NULL) : NULL;
        if (!source || ![(__bridge NSString *)CGImageSourceGetType(source) isEqualToString:@"public.png"]
            || CGImageSourceGetCount(source) != 1) {
            if (source) CFRelease(source);
            reply(0, 0, [NSData data]);
            return;
        }
        NSDictionary *properties = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(source, 0, NULL));
        size_t width = [properties[(__bridge NSString *)kCGImagePropertyPixelWidth] unsignedLongLongValue];
        size_t height = [properties[(__bridge NSString *)kCGImagePropertyPixelHeight] unsignedLongLongValue];
        CGImageRef image = width && height && width <= maxSide && height <= maxSide
            ? CGImageSourceCreateImageAtIndex(source, 0, NULL) : NULL;
        CFRelease(source);
        if (!image || CGImageGetWidth(image) != width || CGImageGetHeight(image) != height) {
            if (image) CGImageRelease(image);
            reply(0, 0, [NSData data]);
            return;
        }
        NSMutableData *pixels = [NSMutableData dataWithLength:width * height * 4];
        CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGContextRef bitmap = CGBitmapContextCreate(pixels.mutableBytes, width, height, 8, width * 4, space,
                                                   kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
        CGColorSpaceRelease(space);
        if (!bitmap) {
            CGImageRelease(image);
            reply(0, 0, [NSData data]);
            return;
        }
        CGContextDrawImage(bitmap, CGRectMake(0, 0, width, height), image);
        CGContextRelease(bitmap);
        CGImageRelease(image);
        reply((NSInteger)width, (NSInteger)height, [pixels copy]);
    }
}

- (void)sandboxState:(void (^)(BOOL, BOOL))reply {
    const char *container = getenv("APP_SANDBOX_CONTAINER_ID");
    const struct passwd *user = getpwuid(getuid());
    DIR *home = user ? opendir(user->pw_dir) : NULL;
    const BOOL denied = user && !home && errno == EPERM;
    if (home) closedir(home);
    reply(container && *container, denied);
}

@end

int main(void) {
    @autoreleasepool {
        NSXPCListener *listener = NSXPCListener.serviceListener;
        __attribute__((objc_precise_lifetime)) Worker *worker = [Worker new];
        listener.delegate = worker;
        [listener resume];
        [[NSRunLoop currentRunLoop] run];
    }
    return 0;
}
