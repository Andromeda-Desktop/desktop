#import "macos/document_client.h"
#import "macos/document_service.h"
#include "document_model.h"
#import "document_snapshot_macos.h"
#import <CoreGraphics/CoreGraphics.h>
#import <CoreText/CoreText.h>
#import <ImageIO/ImageIO.h>
#import <PDFKit/PDFKit.h>
#include <math.h>
#include <unistd.h>
#include <vector>

static void check(BOOL ok, const char *condition) {
    if (!ok) {
        fprintf(stderr, "FAIL %s\n", condition);
        exit(1);
    }
}

static NSData *pdfFixture(NSArray<NSString *> *pages) {
    NSMutableData *data = [NSMutableData data];
    CGDataConsumerRef consumer = CGDataConsumerCreateWithCFData((__bridge CFMutableDataRef)data);
    CGRect page = CGRectMake(0, 0, 612, 792);
    CGContextRef context = CGPDFContextCreate(consumer, &page, NULL);
    check(context != NULL, "PDF writer");
    CTFontRef font = CTFontCreateWithName(CFSTR("Helvetica"), 22, NULL);
    NSDictionary *attributes = @{(__bridge NSString *)kCTFontAttributeName: (__bridge id)font};
    for (NSString *text in pages) {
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

static NSData *rotatedPdfFixture(void) {
    PDFDocument *document = [[PDFDocument alloc] initWithData:pdfFixture(@[@"Orbit and orbit"])];
    check(document.pageCount == 1, "rotated PDF source");
    [document pageAtIndex:0].rotation = 90;
    NSData *data = [document dataRepresentation];
    check(data.length > 0, "rotated PDF writer");
    return data;
}

static NSData *pngFixture(size_t width, size_t height) {
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef bitmap = CGBitmapContextCreate(NULL, width, height, 8, width * 4, space,
                                               CGBitmapInfo(kCGImageAlphaPremultipliedLast) | CGBitmapInfo(kCGBitmapByteOrder32Big));
    CGColorSpaceRelease(space);
    check(bitmap != NULL, "fixture bitmap");
    CGContextSetRGBFillColor(bitmap, 1, 0, 0, 1);
    CGContextFillRect(bitmap, CGRectMake(0, 0, width, height));
    CGContextSetBlendMode(bitmap, kCGBlendModeCopy);
    CGContextSetRGBFillColor(bitmap, 0, 1, 0, 0.5);
    CGContextFillRect(bitmap, CGRectMake(0, 0, 1, 1));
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

static void waitFor(const bool& done) {
    NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:12];
    while (!done && deadline.timeIntervalSinceNow > 0) {
        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
    }
    check(done, "timely completion");
}

int main(int argc, char **argv) {
    @autoreleasepool {
        check(argc == 2, "one temporary fixture directory");
        NSURL *folder = [NSURL fileURLWithPath:[NSString stringWithUTF8String:argv[1]] isDirectory:YES];
        NSData *pdf = selectedSnapshot(folder, @"First – document.pdf", pdfFixture(@[@"First page", @"Andromeda Orbit"]));
        NSData *png = selectedSnapshot(folder, @"Next – image.png", pngFixture(37, 23));

        NSXPCConnection *connection = [[NSXPCConnection alloc] initWithServiceName:DESK_DOCUMENT_SERVICE];
        connection.remoteObjectInterface = DeskDocumentInterface();
        [connection resume];
        id<DeskDocumentService> worker = [connection synchronousRemoteObjectProxyWithErrorHandler:^(NSError *error) {
            fprintf(stderr, "XPC: %s\n", error.localizedDescription.UTF8String);
            exit(2);
        }];
        __block BOOL rejected = NO;
        [worker open:pdf version:DeskDocumentVersion + 1
               reply:^(NSInteger version, DeskDocumentKind kind, NSInteger pages, double, double) {
            rejected = version == DeskDocumentVersion && kind == DeskDocumentInvalid && pages == 0;
        }];
        check(rejected && connection.processIdentifier > 0 && connection.processIdentifier != getpid(),
              "version mismatch rejected out of process");
        printf("PASS sandboxed version rejection: host=%d worker=%d\n", getpid(), connection.processIdentifier);
        [connection invalidate];

        bool done = false;
        viewer::DocumentModel model;
        auto session = preview::openMacDocument(pdf, [&](auto info) {
            check([NSThread isMainThread] && info && info->kind == preview::DocumentInfo::Kind::Pdf &&
                  info->pages == 2 && info->width == 612 && info->height == 792, "PDF page metadata");
            model.reset(info->pages, info->width, info->height);
            done = true;
        });
        check(session != nullptr && !session->render(0, 612, [](auto) {}), "no render before open");
        waitFor(done);
        check(!session->render(2, 612, [](auto) {}) && !session->render(0, 2049, [](auto) {}),
              "refuse out of range page and width");
        model.setViewportWidth(612);
        model.startSearch("Andromeda Orbit");
        while (auto page = model.nextPageToScan()) {
            done = false;
            check(session->matches(*page, model.query(), [&](auto found) {
                check([NSThread isMainThread] && found.has_value(), "search completed");
                if (*page == 0) {
                    check(found->empty(), "no stale match");
                    model.setHits(*page, {});
                } else {
                    check(found->size() == 1, "one match on page two");
                    const auto match = found->begin();
                    check(match->text == model.query() && match->x > 75 && match->x < 85 && match->y > 110 &&
                          match->y < 155 && match->width > 100 && match->height > 5, "selected page two text");
                    model.setHits(*page, {{float(match->x), float(match->y), float(match->x + match->width),
                                           float(match->y + match->height)}});
                }
                done = true;
            }), "dispatch search");
            check(!session->render(0, 612, [](auto) {}), "one outstanding request");
            waitFor(done);
        }
        check(model.hitCount() == 1 && model.nextHit(0) && model.currentHit()->page == 1, "Viewer search navigation");
        const auto index = model.currentHit()->page;
        const auto hit = model.hits(index).front();
        const auto box = model.pageBox(index);
        done = false;
        check(session->render(index, unsigned(box.x1 - box.x0), [&](auto result) {
            check([NSThread isMainThread] && result && result->format == preview::DocumentFrame::Format::OpaqueBgra,
                  "PDF rendered");
            auto& px = result->pixels;
            check(px.width == 612 && px.height == 792 && px.stride == 2448, "page matches Viewer layout");
            unsigned ink = 0;
            for (unsigned y = unsigned(hit.y0); y < unsigned(hit.y1); ++y) {
                for (unsigned x = unsigned(hit.x0); x < unsigned(hit.x1); ++x) {
                    auto i = y * px.stride + 4 * x;
                    ink += px.bytes[i] < 128 && px.bytes[i+3] == 255;
                }
            }
            check(ink > 100 && px.bytes[0] == 255, "page ink intersects native text selection");
            printf("PASS Viewer result page=%zu selected ink=%u pixels at %ux%u\n", index + 1, ink, px.width, px.height);
            done = true;
        }), "dispatch page");
        waitFor(done);
        check(session->render(0, 612, [](auto) { check(NO, "no callback after tab close"); }), "pending page");
        session.reset();
        done = false;
        session = preview::openMacDocument(pngFixture(2049, 1), [&](auto info) {
            check(info && info->width == DeskDocumentMaxSide && info->height == 1, "large image fits the render cap");
            done = true;
        });
        waitFor(done);
        done = false;
        session = preview::openMacDocument(pngFixture(DeskDocumentMaxSourceSide + 1, 1), [&](auto info) {
            check(!info, "oversized image refused");
            done = true;
        });
        waitFor(done);
        done = false;
        session = preview::openMacDocument(rotatedPdfFixture(), [&](auto info) {
            check(info && info->kind == preview::DocumentInfo::Kind::Pdf && info->pages == 1 && info->width == 792 &&
                  info->height == 612, "rotated page is upright");
            done = true;
        });
        waitFor(done);
        done = false;
        std::vector<preview::DocumentMatch> turned;
        check(session->matches(0, "ORBIT", [&](auto found) {
            check(found && found->size() == 2, "every match ignoring case");
            turned = *found;
            done = true;
        }), "dispatch rotated search");
        waitFor(done);
        for (const auto& match : turned) {
            printf("rotated match %s at %.1f,%.1f %.1fx%.1f\n", match.text.c_str(), match.x, match.y, match.width, match.height);
        }
        check(turned[0].y + turned[0].height <= turned[1].y && turned[0].height > turned[0].width,
              "matches in order down the turned line");
        done = false;
        check(session->render(0, 792, [&](auto result) {
            check(result && result->pixels.width == 792 && result->pixels.height == 612, "rotated page rendered");
            auto& px = result->pixels;
            for (const auto& match : turned) {
                unsigned ink = 0;
                for (auto y = unsigned(match.y); y < unsigned(match.y + match.height); ++y) {
                    for (auto x = unsigned(match.x); x < unsigned(match.x + match.width); ++x) {
                        ink += px.bytes[y * px.stride + 4 * x] < 128;
                    }
                }
                check(ink > 50, "rotated ink inside each match");
            }
            done = true;
        }), "dispatch rotated page");
        waitFor(done);
        puts("PASS rotated PDF: upright size, every case-insensitive match, ink inside each match box");
        done = false;
        session = preview::openMacDocument(png, [&](auto info) {
            check(info && info->kind == preview::DocumentInfo::Kind::Image && info->width == 37 &&
                  info->height == 23 && info->pages == 1, "PNG dimensions");
            done = true;
        });
        waitFor(done);
        check(!session->matches(0, "image", [](auto) {}), "no text search on PNG");
        done = false;
        preview::Pixels saved;
        check(session->render(0, 37, [&](auto result) {
            check(result && result->format == preview::DocumentFrame::Format::StraightRgba, "image rendered");
            saved = result->pixels;
            done = true;
        }), "dispatch image");
        waitFor(done);
        session.reset();
        check(saved.owner != nullptr && saved.bytes.size() == 37 * 23 * 4, "owned image after close");
        const auto rgba = saved.bytes;
        for (NSUInteger i = 0; i < rgba.size(); i += 4) {
            if (i == 22 * saved.stride) {
                check(rgba[i] == 0 && rgba[i+1] == 255 && rgba[i+2] == 0 && abs(int(rgba[i+3]) - 128) <= 1,
                      "upright straight-alpha pixel");
            } else {
                check(rgba[i] == 255 && rgba[i+1] == 0 && rgba[i+2] == 0 && rgba[i+3] == 255, "PNG RGBA");
            }
        }
        puts("PASS single-flight session, close during render, oversized PNG rejected, straight-alpha PNG survives close");
        puts("PASS worker-thread file snapshots, input cap, folder refusal, original gone before XPC");
    }
    return 0;
}
