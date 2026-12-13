#pragma once

#import <Foundation/Foundation.h>

#include "document_session.h"

namespace preview {
  [[nodiscard]] std::unique_ptr<DocumentSession> openMacDocument(NSData* snapshot, DocumentSession::Opened reply);
} // namespace preview
