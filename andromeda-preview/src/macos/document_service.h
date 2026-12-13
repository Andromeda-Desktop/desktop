#import <Foundation/Foundation.h>

#define DESK_DOCUMENT_SERVICE @"dev.andromeda.Viewer.Documents"

static const NSInteger DeskDocumentVersion = 1;
static const NSUInteger DeskDocumentMaxBytes = 32 * 1024 * 1024;
static const int DeskDocumentMaxSide = 2048;
static const int DeskDocumentMaxPages = 10000;
static const int DeskDocumentMaxPoints = 14400;

typedef NS_ENUM(NSInteger, DeskDocumentKind) {
    DeskDocumentInvalid, DeskDocumentPDF, DeskDocumentPNG
};

@protocol DeskDocumentService
- (void)open:(NSData *)bytes version:(NSInteger)version
       reply:(void (^)(NSInteger, DeskDocumentKind, NSInteger, double, double))reply;
- (void)renderPage:(NSInteger)index width:(NSInteger)width
             reply:(void (^)(NSInteger, NSInteger, NSData *))reply;
- (void)findOnPage:(NSInteger)index text:(NSString *)query
             reply:(void (^)(BOOL, NSString *, double, double, double, double))reply;
@end
