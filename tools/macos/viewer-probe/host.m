#import "DocumentProbe.h"
#import "document_snapshot_macos.h"
#import <CoreGraphics/CoreGraphics.h>
#import <CoreText/CoreText.h>
#import <ImageIO/ImageIO.h>
#include <math.h>
#include <unistd.h>

static void check(BOOL ok, const char *condition) {
    if (!ok) {
        fprintf(stderr, "FAIL %s\n", condition);
        exit(1);
    }
}

static NSData *pdfFixture(void) {
    NSMutableData *data = [NSMutableData data];
    CGDataConsumerRef consumer = CGDataConsumerCreateWithCFData((__bridge CFMutableDataRef)data);
    CGRect page = CGRectMake(0, 0, 612, 792);
    CGContextRef context = CGPDFContextCreate(consumer, &page, NULL);
    check(context != NULL, "PDF writer");
    CTFontRef font = CTFontCreateWithName(CFSTR("Helvetica"), 22, NULL);
    NSDictionary *attributes = @{(__bridge NSString *)kCTFontAttributeName: (__bridge id)font};
    for (NSString *text in @[@"First page", @"Andromeda Orbit"]) {
        CGPDFContextBeginPage(context, NULL);
        NSAttributedString *string = [[NSAttributedString alloc] initWithString:text attributes:attributes];
        CTLineRef line = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)string);
        CGContextSetTextPosition(context, 80, 640);
        CTLineDraw(line, context);
        CFRelease(line);
        CGPDFContextEndPage(context);
    }
    CFRelease(font);
    CGPDFContextClose(context);
    CGContextRelease(context);
    CGDataConsumerRelease(consumer);
    return [data copy];
}

static NSData *pngFixture(size_t width, size_t height) {
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef bitmap = CGBitmapContextCreate(NULL, width, height, 8, width * 4, space,
                                               kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
    CGColorSpaceRelease(space);
    check(bitmap != NULL, "fixture bitmap");
    CGContextSetRGBFillColor(bitmap, 1, 0, 0, 1);
    CGContextFillRect(bitmap, CGRectMake(0, 0, width, height));
    CGImageRef image = CGBitmapContextCreateImage(bitmap);
    NSMutableData *data = [NSMutableData data];
    CGImageDestinationRef destination = CGImageDestinationCreateWithData((__bridge CFMutableDataRef)data,
                                                                         CFSTR("public.png"), 1, NULL);
    check(destination && image, "PNG writer");
    CGImageDestinationAddImage(destination, image, NULL);
    check(CGImageDestinationFinalize(destination), "PNG encoding");
    CFRelease(destination);
    CGImageRelease(image);
    CGContextRelease(bitmap);
    return [data copy];
}

static NSData *selectedSnapshot(NSURL *folder, NSString *name, NSData *fixture) {
    NSURL *url = [folder URLByAppendingPathComponent:name];
    check([fixture writeToURL:url atomically:YES], "write fixture");
    NSURL *link = [folder URLByAppendingPathComponent:[@"link-" stringByAppendingString:name]];
    check([NSFileManager.defaultManager createSymbolicLinkAtURL:link withDestinationURL:url error:NULL], "symlink fixture");
    check(DeskReadDocumentSnapshot(url, fixture.length) == nil, "no document IO on main thread");
    __block NSData *snapshot = nil;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        @autoreleasepool {
            check(DeskReadDocumentSnapshot(folder, fixture.length) == nil, "reject folder");
            check(DeskReadDocumentSnapshot(url, fixture.length - 1) == nil, "input limit before read");
            check([DeskReadDocumentSnapshot(link, fixture.length) isEqualToData:fixture], "symlinked document reads its target");
            snapshot = DeskReadDocumentSnapshot(url, fixture.length);
            dispatch_semaphore_signal(done);
        }
    });
    check(dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC)) == 0, "snapshot timely");
    check([snapshot isEqualToData:fixture], "selected bytes match");
    check([NSFileManager.defaultManager removeItemAtURL:link error:NULL], "discard symlink");
    check([NSFileManager.defaultManager removeItemAtURL:url error:NULL], "discard original before XPC decode");
    return snapshot;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        check(argc == 2, "one temporary fixture directory");
        NSURL *folder = [NSURL fileURLWithPath:[NSString stringWithUTF8String:argv[1]] isDirectory:YES];
        NSXPCConnection *connection = [[NSXPCConnection alloc] initWithServiceName:PROBE_SERVICE];
        connection.remoteObjectInterface = [NSXPCInterface interfaceWithProtocol:@protocol(DocumentProbe)];
        [connection resume];
        id<DocumentProbe> worker = [connection synchronousRemoteObjectProxyWithErrorHandler:^(NSError *error) {
            fprintf(stderr, "XPC: %s\n", error.localizedDescription.UTF8String);
            exit(2);
        }];
        NSData *pdf = selectedSnapshot(folder, @"First – document.pdf", pdfFixture());
        __block int replies = 0;
        [worker searchPDF:pdf forText:@"Andromeda Orbit" reply:^(NSInteger page, NSString *text,
                                                                double x, double y, double width, double height) {
            check(page == 1 && [text isEqualToString:@"Andromeda Orbit"], "selected text on page two");
            check(isfinite(x) && isfinite(y) && isfinite(width) && isfinite(height)
                  && x > 75 && x < 85 && y > 110 && y < 155 && width > 100 && x + width < 612
                  && height > 5 && y + height < 200, "selection bounds in top-left page points");
            printf("PASS PDF page=%ld selected=%s bounds=%.1f,%.1f %.1fx%.1f\n",
                   (long)page + 1, text.UTF8String, x, y, width, height);
            ++replies;
        }];
        pid_t pid = connection.processIdentifier;
        check(pid > 0 && pid != getpid(), "worker must be out of process");
        [worker searchPDF:pdf forText:@"no such phrase" reply:^(NSInteger page, NSString *text,
                                                                double x, double y, double width, double height) {
            check(page == -1 && text.length == 0 && width == 0 && height == 0, "no stale selection on miss");
            ++replies;
        }];
        [worker decodePNG:pngFixture(513, 1) reply:^(NSInteger width, NSInteger height, NSData *pixels) {
            check(width == 0 && height == 0 && pixels.length == 0, "reject oversized image before decode");
            ++replies;
        }];
        NSData *png = selectedSnapshot(folder, @"Next – image.png", pngFixture(37, 23));
        [worker decodePNG:png reply:^(NSInteger width, NSInteger height, NSData *pixels) {
            check(width == 37 && height == 23 && pixels.length == 37 * 23 * 4, "PNG dimensions and storage");
            const uint8_t *rgba = pixels.bytes;
            for (NSUInteger i = 0; i < pixels.length; i += 4) {
                check(rgba[i] == 255 && rgba[i+1] == 0 && rgba[i+2] == 0 && rgba[i+3] == 255, "PNG RGBA");
            }
            ++replies;
        }];
        check(replies == 4 && connection.processIdentifier == pid, "four replies from one worker");
        printf("PASS no stale match, oversized image refused, then 37x23 RGBA decoded; host=%d worker=%d\n",
               getpid(), pid);
        puts("PASS worker-thread file snapshots, input cap, folder refusal, original gone before XPC");
        [connection invalidate];
    }
    return 0;
}
