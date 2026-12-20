#import <AppKit/AppKit.h>

#include "core/log.h"

#include <string>

namespace {
  constexpr Logger kLog("app");
}

void openUriWith(const std::string& bundleId, const std::string& uri) {
  NSURL* url = [NSURL URLWithString:[NSString stringWithUTF8String:uri.c_str()]];
  if (url == nil) {
    kLog.warn("open: not a URI: {}", uri);
    return;
  }
  NSWorkspace* workspace = NSWorkspace.sharedWorkspace;
  NSURL* app = [workspace URLForApplicationWithBundleIdentifier:[NSString stringWithUTF8String:bundleId.c_str()]];
  if (app == nil) {
    kLog.info("{} is not installed; using the default app for {}", bundleId, uri);
    if (![workspace openURL:url]) {
      kLog.warn("open {}: no app took it", uri);
    }
    return;
  }
  [workspace openURLs:@[ url ]
      withApplicationAtURL:app
             configuration:NSWorkspaceOpenConfiguration.configuration
         completionHandler:^(NSRunningApplication* /*running*/, NSError* error) {
           if (error != nil) {
             kLog.warn("open {} in {}: {}", uri, bundleId, error.localizedDescription.UTF8String);
           }
         }];
}
