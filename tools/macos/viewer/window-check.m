#import <AppKit/AppKit.h>
#import <ImageIO/ImageIO.h>
#import <CoreText/CoreText.h>

static int fixtures(NSString *folder) {
    NSURL *base = [NSURL fileURLWithPath:folder isDirectory:YES];
    NSURL *pdf = [base URLByAppendingPathComponent:@"Orbit – notes.pdf"];
    CGRect box = CGRectMake(0, 0, 612, 792);
    CGContextRef ctx = CGPDFContextCreateWithURL((__bridge CFURLRef)pdf, &box, NULL);
    if (!ctx) return 1;
    CTFontRef font = CTFontCreateWithName(CFSTR("Helvetica"), 35, NULL);
    NSDictionary *attributes = @{(__bridge NSString *)kCTFontAttributeName: (__bridge id)font};
    for (NSString *name in @[@"Andromeda Viewer", @"Orbit"]) {
        CGPDFContextBeginPage(ctx, NULL);
        if ([name isEqual:@"Orbit"]) {
            CGContextSetRGBFillColor(ctx, 0.98, 0.44, 0.05, 1);
        } else {
            CGContextSetRGBFillColor(ctx, 0.08, 0.23, 0.95, 1);
        }
        CGContextFillRect(ctx, CGRectMake(70, 410, 472, 220));
        CGContextSetRGBFillColor(ctx, 0, 0, 0, 1);
        NSAttributedString *text = [[NSAttributedString alloc] initWithString:name attributes:attributes];
        CTLineRef line = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)text);
        CGContextSetTextPosition(ctx, 70, 680);
        CTLineDraw(line, ctx);
        CFRelease(line);
        CGPDFContextEndPage(ctx);
    }
    CFRelease(font);
    CGPDFContextClose(ctx);
    CGContextRelease(ctx);

    NSURL *png = [base URLByAppendingPathComponent:@"Picture – link.png"];
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef bitmap = CGBitmapContextCreate(NULL, 640, 400, 8, 640 * 4, space, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
    CGColorSpaceRelease(space);
    if (!bitmap) return 1;
    CGContextSetRGBFillColor(bitmap, 0.02, 0.88, 0.20, 1);
    CGContextFillRect(bitmap, CGRectMake(0, 0, 640, 400));
    CGContextSetRGBFillColor(bitmap, 1, 1, 1, 1);
    CGContextFillEllipseInRect(bitmap, CGRectMake(240, 120, 160, 160));
    CGImageRef image = CGBitmapContextCreateImage(bitmap);
    CGImageDestinationRef output = CGImageDestinationCreateWithURL((__bridge CFURLRef)png, CFSTR("public.png"), 1, NULL);
    if (!image || !output) return 1;
    CGImageDestinationAddImage(output, image, NULL);
    BOOL ok = CGImageDestinationFinalize(output);
    CFRelease(output);
    CGImageRelease(image);
    CGContextRelease(bitmap);
    return ok ? 0 : 1;
}

static int verify(NSString *path, NSString *color) {
    NSURL *url = [NSURL fileURLWithPath:path];
    CGImageSourceRef src = CGImageSourceCreateWithURL((__bridge CFURLRef)url, NULL);
    CGImageRef image = src ? CGImageSourceCreateImageAtIndex(src, 0, NULL) : NULL;
    if (!image) return 1;
    size_t w = CGImageGetWidth(image), h = CGImageGetHeight(image);
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef ctx = CGBitmapContextCreate(NULL, w, h, 8, 4 * w, space,
                                             kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
    if (!ctx) return 1;
    CGContextDrawImage(ctx, CGRectMake(0, 0, w, h), image);
    uint8_t *data = CGBitmapContextGetData(ctx);
    size_t hits = 0;
    BOOL blue = [color isEqual:@"blue"], orange = [color isEqual:@"orange"];
    for (size_t y = 0; y < h; ++y) {
        for (size_t x = w / 3; x < w; ++x) {
            uint8_t *p = data + 4 * (y * w + x);
            hits += orange ? (p[0] > 210 && p[1] > 65 && p[1] < 160 && p[2] < 75)
                           : (p[0] < 80 && (blue ? (p[1] < 110 && p[2] > 190) : (p[1] > 170 && p[2] < 110)));
        }
    }
    CGContextRelease(ctx);
    CGImageRelease(image);
    CGColorSpaceRelease(space);
    CFRelease(src);
    if (hits < w * h / 25) return 1;
    printf("%zu matching pixels in %zux%zu\n", hits, w, h);
    return 0;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc < 3) return 2;
        NSString *op = @(argv[1]), *path = @(argv[2]);
        if ([op isEqual:@"fixtures"]) return fixtures(path);
        if ([op isEqual:@"verify"] && argc == 4) return verify(path, @(argv[3]));
        NSURL *expected = [NSURL fileURLWithPath:path].URLByResolvingSymlinksInPath;
        for (NSRunningApplication *app in [NSRunningApplication runningApplicationsWithBundleIdentifier:@"dev.andromeda.Viewer"]) {
            if (![app.bundleURL.URLByResolvingSymlinksInPath.path isEqual:expected.path]) continue;
            if ([op isEqual:@"quit"] && argc == 4 && app.processIdentifier == atoi(argv[3])) {
                return [app terminate] ? 0 : 1;
            }
            if ([op isEqual:@"find"] && argc == 4 && app.processIdentifier == atoi(argv[3])) {
                if (!CGPreflightPostEventAccess()) return 77;
                // Viewer binds Ctrl+F. A lowercase b occurs only on the second page (Orbit).
                const CGKeyCode keys[] = {3, 11};
                for (int i = 0; i < 2; ++i) {
                    for (int down = 1; down >= 0; --down) {
                        CGEventRef event = CGEventCreateKeyboardEvent(NULL, keys[i], down);
                        if (!event) return 1;
                        CGEventSetFlags(event, i == 0 ? kCGEventFlagMaskControl : 0);
                        CGEventPostToPid(app.processIdentifier, event);
                        CFRelease(event);
                    }
                    [NSThread sleepForTimeInterval:0.25];
                }
                return 0;
            }
            if (![op isEqual:@"window"]) continue;
            NSArray *windows = CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID));
            for (NSDictionary *item in windows) {
                if ([item[(id)kCGWindowOwnerPID] intValue] != app.processIdentifier ||
                    [item[(id)kCGWindowLayer] intValue] != 0) continue;
                printf("%d %u\n", app.processIdentifier, [item[(id)kCGWindowNumber] unsignedIntValue]);
                return 0;
            }
        }
        return 1;
    }
}
