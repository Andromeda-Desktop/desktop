#import "document_service.h"
#import <ImageIO/ImageIO.h>
#import <PDFKit/PDFKit.h>

static BOOL validBox(CGRect box) {
    return isfinite(box.origin.x) && isfinite(box.origin.y) &&
           box.size.width >= 1 && box.size.width <= DeskDocumentMaxPoints &&
           box.size.height >= 1 && box.size.height <= DeskDocumentMaxPoints;
}

@interface Document : NSObject <DeskDocumentService>
@end

@implementation Document {
    PDFDocument *_pdf;
    NSData *_png;
    CGSize _imageSize;
    BOOL _opened;
}

- (PDFPage *)page:(NSInteger)index {
    if (index < 0 || (NSUInteger)index >= _pdf.pageCount) return nil;
    PDFPage *page = [_pdf pageAtIndex:(NSUInteger)index];
    return page.rotation == 0 && validBox([page boundsForBox:kPDFDisplayBoxCropBox]) ? page : nil;
}

- (void)open:(NSData *)bytes version:(NSInteger)version
       reply:(void (^)(NSInteger, DeskDocumentKind, NSInteger, double, double))reply {
    @autoreleasepool {
        if (!_opened && version == DeskDocumentVersion && bytes.length && bytes.length <= DeskDocumentMaxBytes) {
            _opened = YES;
            if (bytes.length >= 5 && memcmp(bytes.bytes, "%PDF-", 5) == 0) {
                _pdf = [[PDFDocument alloc] initWithData:bytes];
                PDFPage *first = !_pdf.isLocked && _pdf.pageCount <= DeskDocumentMaxPages ? [self page:0] : nil;
                if (first) {
                    CGSize size = [first boundsForBox:kPDFDisplayBoxCropBox].size;
                    reply(version, DeskDocumentPDF, (NSInteger)_pdf.pageCount, size.width, size.height);
                    return;
                }
                _pdf = nil;
            } else {
                CGImageSourceRef source = CGImageSourceCreateWithData((__bridge CFDataRef)bytes, NULL);
                NSDictionary *properties = nil;
                if (source && [(__bridge NSString *)CGImageSourceGetType(source) isEqualToString:@"public.png"]
                    && CGImageSourceGetCount(source) == 1) {
                    properties = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(source, 0, NULL));
                }
                if (source) CFRelease(source);
                NSUInteger width = [properties[(__bridge NSString *)kCGImagePropertyPixelWidth] unsignedIntegerValue];
                NSUInteger height = [properties[(__bridge NSString *)kCGImagePropertyPixelHeight] unsignedIntegerValue];
                NSUInteger orientation = [properties[(__bridge NSString *)kCGImagePropertyOrientation] unsignedIntegerValue];
                if (width && height && width <= DeskDocumentMaxSide && height <= DeskDocumentMaxSide && orientation <= 1) {
                    _png = bytes;
                    _imageSize = CGSizeMake(width, height);
                    reply(version, DeskDocumentPNG, 1, width, height);
                    return;
                }
            }
        }
        reply(DeskDocumentVersion, DeskDocumentInvalid, 0, 0, 0);
    }
}

- (void)renderPage:(NSInteger)index width:(NSInteger)width
             reply:(void (^)(NSInteger, NSInteger, NSData *))reply {
    @autoreleasepool {
        PDFPage *page = [self page:index];
        const BOOL image = _png && index == 0;
        CGRect crop = image ? (CGRect){CGPointZero, _imageSize} : [page boundsForBox:kPDFDisplayBoxCropBox];
        if ((!page && !image) || width <= 0 || width > DeskDocumentMaxSide || (image && width != _imageSize.width)) {
            reply(0, 0, [NSData data]);
            return;
        }
        NSInteger height = (NSInteger)ceil(width * crop.size.height / crop.size.width);
        if (height <= 0 || height > DeskDocumentMaxSide) {
            reply(0, 0, [NSData data]);
            return;
        }
        NSMutableData *pixels = [NSMutableData dataWithLength:(NSUInteger)(width * height * 4)];
        CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGBitmapInfo format = image ? kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big
                                    : kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little;
        CGContextRef bitmap = CGBitmapContextCreate(pixels.mutableBytes, width, height, 8, width * 4, space, format);
        CGColorSpaceRelease(space);
        if (!bitmap) {
            reply(0, 0, [NSData data]);
            return;
        }
        if (image) {
            CGImageSourceRef source = CGImageSourceCreateWithData((__bridge CFDataRef)_png, NULL);
            CGImageRef cg = source ? CGImageSourceCreateImageAtIndex(source, 0, NULL) : NULL;
            if (source) CFRelease(source);
            if (!cg || CGImageGetWidth(cg) != (size_t)width || CGImageGetHeight(cg) != (size_t)height) {
                if (cg) CGImageRelease(cg);
                CGContextRelease(bitmap);
                reply(0, 0, [NSData data]);
                return;
            }
            CGContextDrawImage(bitmap, crop, cg);
            CGImageRelease(cg);
        } else {
            CGContextSetRGBFillColor(bitmap, 1, 1, 1, 1);
            CGContextFillRect(bitmap, CGRectMake(0, 0, width, height));
            CGContextScaleCTM(bitmap, width / crop.size.width, height / crop.size.height);
            CGContextTranslateCTM(bitmap, -crop.origin.x, -crop.origin.y);
            [page drawWithBox:kPDFDisplayBoxCropBox toContext:bitmap];
        }
        CGContextRelease(bitmap);
        if (image) {
            // Viewer uploads straight-alpha RGBA; CoreGraphics draws premultiplied components.
            uint8_t *rgba = pixels.mutableBytes;
            for (NSUInteger i = 0; i < pixels.length; i += 4) {
                unsigned alpha = rgba[i + 3];
                if (!alpha || alpha == 255) continue;
                for (NSUInteger c = i; c < i + 3; ++c) {
                    rgba[c] = (uint8_t)MIN(255U, (rgba[c] * 255U + alpha / 2) / alpha);
                }
            }
        }
        reply(width, height, [pixels copy]);
    }
}

- (void)findOnPage:(NSInteger)index text:(NSString *)query
             reply:(void (^)(BOOL, NSString *, double, double, double, double))reply {
    @autoreleasepool {
        PDFPage *page = [self page:index];
        if (!page || !query.length || [query lengthOfBytesUsingEncoding:NSUTF8StringEncoding] > 256) {
            reply(NO, @"", 0, 0, 0, 0);
            return;
        }
        NSString *text = page.string;
        NSRange range = text ? [text rangeOfString:query options:NSLiteralSearch] : NSMakeRange(NSNotFound, 0);
        if (range.location == NSNotFound) {
            reply(YES, @"", 0, 0, 0, 0);
            return;
        }
        PDFSelection *selection = [page selectionForRange:range];
        CGRect crop = [page boundsForBox:kPDFDisplayBoxCropBox];
        CGRect box = [selection boundsForPage:page];
        if (![selection.string isEqualToString:query] || CGRectIsEmpty(box) || !CGRectContainsRect(crop, box)) {
            reply(NO, @"", 0, 0, 0, 0);
            return;
        }
        reply(YES, selection.string, CGRectGetMinX(box) - CGRectGetMinX(crop), CGRectGetMaxY(crop) - CGRectGetMaxY(box),
              box.size.width, box.size.height);
    }
}

@end

@interface Listener : NSObject <NSXPCListenerDelegate>
@end

@implementation Listener
- (BOOL)listener:(NSXPCListener *)listener shouldAcceptNewConnection:(NSXPCConnection *)client {
    client.exportedInterface = [NSXPCInterface interfaceWithProtocol:@protocol(DeskDocumentService)];
    client.exportedObject = [Document new];
    [client resume];
    return YES;
}
@end

int main(void) {
    @autoreleasepool {
        NSXPCListener *listener = NSXPCListener.serviceListener;
        __attribute__((objc_precise_lifetime)) Listener *delegate = [Listener new];
        listener.delegate = delegate;
        [listener resume];
        [[NSRunLoop currentRunLoop] run];
    }
    return 0;
}
