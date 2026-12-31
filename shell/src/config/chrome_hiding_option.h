#pragma once

#include "config/enum_option.h"
#include "util/chrome_hiding.h"

constexpr EnumOption<shell::ChromeHiding> kChromeHidings[] = {
    {shell::ChromeHiding::Never, "never", "settings.options.chrome-hide.never"},
    {shell::ChromeHiding::WhenCovered, "covered", "settings.options.chrome-hide.covered"},
    {shell::ChromeHiding::Always, "always", "settings.options.chrome-hide.always"},
};
