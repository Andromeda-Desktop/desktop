#import <Foundation/Foundation.h>

#define PROBE_SERVICE @"dev.andromeda.ViewerProbe.Documents"

@protocol DocumentProbe
- (void)searchPDF:(NSData *)bytes
          forText:(NSString *)query
            reply:(void (^)(NSInteger pageIndex, NSString *text, double x, double y, double width, double height))reply;
- (void)decodePNG:(NSData *)bytes reply:(void (^)(NSInteger width, NSInteger height, NSData *pixels))reply;
@end
