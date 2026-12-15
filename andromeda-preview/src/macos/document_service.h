#import <Foundation/Foundation.h>

#define DESK_DOCUMENT_SERVICE @"dev.andromeda.Viewer.Documents"

static const NSInteger DeskDocumentVersion = 2;
static const NSUInteger DeskDocumentMaxBytes = 32 * 1024 * 1024;
static const int DeskDocumentMaxSide = 2048;
static const int DeskDocumentMaxSourceSide = 16384; // a larger PNG is refused before it is decoded
static const int DeskDocumentMaxPages = 10000;
static const int DeskDocumentMaxPoints = 14400;
static const NSUInteger DeskDocumentMaxMatches = 256; // per page

typedef NS_ENUM(NSInteger, DeskDocumentKind) {
    DeskDocumentInvalid, DeskDocumentPDF, DeskDocumentPNG
};

@protocol DeskDocumentService
- (void)open:(NSData *)bytes version:(NSInteger)version
       reply:(void (^)(NSInteger, DeskDocumentKind, NSInteger, double, double))reply;
- (void)renderPage:(NSInteger)index width:(NSInteger)width
             reply:(void (^)(NSInteger, NSInteger, NSData *))reply;
// Every match on the page, ignoring case and diacritics: its text, and x, y, width, height per match
// in top-left points of the upright page.
- (void)findOnPage:(NSInteger)index text:(NSString *)query
             reply:(void (^)(BOOL, NSArray<NSString *> *, NSData *))reply;
@end

static inline NSXPCInterface *DeskDocumentInterface(void) {
    NSXPCInterface *interface = [NSXPCInterface interfaceWithProtocol:@protocol(DeskDocumentService)];
    [interface setClasses:[NSSet setWithObjects:NSArray.class, NSString.class, nil]
              forSelector:@selector(findOnPage:text:reply:) argumentIndex:1 ofReply:YES];
    return interface;
}
