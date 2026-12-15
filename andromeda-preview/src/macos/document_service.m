#import "document_service.h"
#import <ImageIO/ImageIO.h>
#import <PDFKit/PDFKit.h>

static BOOL validBox(CGRect box) {
    return isfinite(box.origin.x) && isfinite(box.origin.y) &&
           box.size.width >= 1 && box.size.width <= DeskDocumentMaxPoints &&
           box.size.height >= 1 && box.size.height <= DeskDocumentMaxPoints;
}

static CGSize uprightSize(PDFPage *page) {
    CGSize size = [page boundsForBox:kPDFDisplayBoxCropBox].size;
    return page.rotation % 180 ? CGSizeMake(size.height, size.width) : size;
}

// Maps page space onto the crop box turned by the page's /Rotate, origin at its bottom left.
static CGAffineTransform uprightTransform(PDFPage *page) {
    CGRect crop = [page boundsForBox:kPDFDisplayBoxCropBox];
    const CGFloat w = crop.size.width, h = crop.size.height;
    CGAffineTransform upright = CGAffineTransformIdentity;
    switch (page.rotation) {
        case 90: upright = CGAffineTransformMake(0, -1, 1, 0, 0, w); break;
        case 180: upright = CGAffineTransformMake(-1, 0, 0, -1, w, h); break;
        case 270: upright = CGAffineTransformMake(0, 1, -1, 0, h, 0); break;
        default: break;
    }
    return CGAffineTransformTranslate(upright, -crop.origin.x, -crop.origin.y);
}

@interface Document : NSObject <DeskDocumentService>
@end

@implementation Document {
    PDFDocument *_pdf;
    CGImageRef _image;
    BOOL _opened;
}

- (void)dealloc {
    CGImageRelease(_image);
}

- (PDFPage *)page:(NSInteger)index {
    if (index < 0 || (NSUInteger)index >= _pdf.pageCount) return nil;
    PDFPage *page = [_pdf pageAtIndex:(NSUInteger)index];
    return validBox([page boundsForBox:kPDFDisplayBoxCropBox]) ? page : nil;
}

// Decodes the PNG upright and no larger than the render limit.
- (CGImageRef)decodePNG:(NSData *)bytes CF_RETURNS_RETAINED {
    CGImageSourceRef source = CGImageSourceCreateWithData((__bridge CFDataRef)bytes, NULL);
    if (!source) return NULL;
    CGImageRef image = NULL;
    if ([(__bridge NSString *)CGImageSourceGetType(source) isEqualToString:@"public.png"] && CGImageSourceGetCount(source) == 1) {
        NSDictionary *properties = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(source, 0, NULL));
        NSUInteger width = [properties[(__bridge NSString *)kCGImagePropertyPixelWidth] unsignedIntegerValue];
        NSUInteger height = [properties[(__bridge NSString *)kCGImagePropertyPixelHeight] unsignedIntegerValue];
        if (width && height && width <= DeskDocumentMaxSourceSide && height <= DeskDocumentMaxSourceSide) {
            NSDictionary *options = @{
                (__bridge NSString *)kCGImageSourceCreateThumbnailFromImageAlways: @YES,
                (__bridge NSString *)kCGImageSourceCreateThumbnailWithTransform: @YES,
                (__bridge NSString *)kCGImageSourceShouldCacheImmediately: @YES,
                (__bridge NSString *)kCGImageSourceThumbnailMaxPixelSize: @(MIN(MAX(width, height), (NSUInteger)DeskDocumentMaxSide)),
            };
            image = CGImageSourceCreateThumbnailAtIndex(source, 0, (__bridge CFDictionaryRef)options);
        }
    }
    CFRelease(source);
    if (image && (CGImageGetWidth(image) > DeskDocumentMaxSide || CGImageGetHeight(image) > DeskDocumentMaxSide)) {
        CGImageRelease(image);
        image = NULL;
    }
    return image;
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
                    CGSize size = uprightSize(first);
                    reply(version, DeskDocumentPDF, (NSInteger)_pdf.pageCount, size.width, size.height);
                    return;
                }
                _pdf = nil;
            } else {
                _image = [self decodePNG:bytes];
                if (_image) {
                    reply(version, DeskDocumentPNG, 1, CGImageGetWidth(_image), CGImageGetHeight(_image));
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
        const BOOL image = _image && index == 0;
        const CGSize upright = image ? CGSizeMake(CGImageGetWidth(_image), CGImageGetHeight(_image)) : uprightSize(page);
        if ((!page && !image) || width <= 0 || width > DeskDocumentMaxSide || (image && width != upright.width)) {
            reply(0, 0, [NSData data]);
            return;
        }
        NSInteger height = image ? (NSInteger)upright.height : (NSInteger)ceil(width * upright.height / upright.width);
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
            CGContextDrawImage(bitmap, CGRectMake(0, 0, width, height), _image);
        } else {
            CGContextSetRGBFillColor(bitmap, 1, 1, 1, 1);
            CGContextFillRect(bitmap, CGRectMake(0, 0, width, height));
            CGContextScaleCTM(bitmap, width / upright.width, height / upright.height);
            CGContextConcatCTM(bitmap, uprightTransform(page));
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
             reply:(void (^)(BOOL, NSArray<NSString *> *, NSData *))reply {
    @autoreleasepool {
        PDFPage *page = [self page:index];
        if (!page || !query.length || [query lengthOfBytesUsingEncoding:NSUTF8StringEncoding] > 256) {
            reply(NO, @[], [NSData data]);
            return;
        }
        NSString *text = page.string ?: @"";
        const CGSize size = uprightSize(page);
        const CGRect bounds = CGRectMake(0, 0, size.width, size.height);
        const CGAffineTransform upright = uprightTransform(page);
        NSMutableArray<NSString *> *texts = [NSMutableArray array];
        NSMutableData *boxes = [NSMutableData data];
        NSRange rest = NSMakeRange(0, text.length);
        while (texts.count < DeskDocumentMaxMatches) {
            NSRange range = [text rangeOfString:query options:NSCaseInsensitiveSearch | NSDiacriticInsensitiveSearch range:rest];
            if (range.location == NSNotFound || range.length == 0) break;
            rest = NSMakeRange(NSMaxRange(range), text.length - NSMaxRange(range));
            PDFSelection *selection = [page selectionForRange:range];
            CGRect box = CGRectApplyAffineTransform([selection boundsForPage:page], upright);
            // Text clipped away by the crop box is not on the page the reader sees.
            if (CGRectIsEmpty(box) || !CGRectContainsRect(CGRectInset(bounds, -0.5, -0.5), box)) continue;
            box = CGRectIntersection(box, bounds);
            if (CGRectIsEmpty(box)) continue;
            const double values[4] = {CGRectGetMinX(box), size.height - CGRectGetMaxY(box), box.size.width, box.size.height};
            [boxes appendBytes:values length:sizeof values];
            [texts addObject:[text substringWithRange:range]];
        }
        reply(YES, texts, boxes);
    }
}

@end

@interface Listener : NSObject <NSXPCListenerDelegate>
@end

@implementation Listener
- (BOOL)listener:(NSXPCListener *)listener shouldAcceptNewConnection:(NSXPCConnection *)client {
    client.exportedInterface = DeskDocumentInterface();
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
