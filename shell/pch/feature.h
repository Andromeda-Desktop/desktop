#pragma once

// Precompiled only in the quick build (just quick): what a feature reads and does not change while it is worked on.
#include "pch/std.h"

#include "app_catalog/desktop_entry.h"
#include "clipboard/clipboard_service.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "core/timer_manager.h"
#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "render/render_context.h"
#include "ui/builders.h"
#include "ui/controls/virtual_grid_view.h"
#include "ui/controls/virtual_list_view.h"
#include "util/file_utils.h"
#include "util/fuzzy_match.h"
#include "util/string_utils.h"
