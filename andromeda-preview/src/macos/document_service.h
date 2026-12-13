#import <Foundation/Foundation.h>

#define DESK_DOCUMENT_SERVICE @"dev.andromeda.Viewer.Documents"

enum {
    DeskDocumentVersion = 1,
    DeskDocumentMaxBytes = 32 * 1024 * 1024,
    DeskDocumentMaxSide = 2048,
    DeskDocumentMaxPages = 10000,
    DeskDocumentMaxPoints = 14400
};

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
