#pragma once

#include "ui/text/document_input.h"

namespace editor {
  [[nodiscard]] desk::text::DocumentInput::Markup syntax(std::string_view language, std::function<void()> ready);
}
