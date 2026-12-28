#include "i18n/strings.h"

#include "andromeda_data_dir.h"
#include "core/log.h"

#include <filesystem>
#include <format>
#include <utility>

namespace strings {

  namespace {
    constexpr Logger kLog("i18n");
    std::function<std::string()> g_languageProvider;

    struct Loaded {
      std::string language;
      i18n::Catalog active;
      i18n::Catalog fallback;
      bool ready = false;
    };

    void read(const std::filesystem::path& file, i18n::Catalog& out) {
      std::string error;
      if (i18n::readCatalogFile(file, out, "compositor", &error) == i18n::CatalogRead::Invalid) {
        kLog.warn("{}: {}", file.string(), error);
      }
    }

    const Loaded& loaded() {
      static Loaded s;
      const std::string language = g_languageProvider ? g_languageProvider() : std::string{};
      if (s.ready && s.language == language) {
        return s;
      }
      const std::filesystem::path dir = i18n::catalogDir(
          andromeda::kTranslationsSourceDir,
          std::filesystem::path(andromeda::kDataDir) / "andromeda" / "translations" / "compositor"
      );
      s = Loaded{.language = language, .active = {}, .fallback = {}, .ready = true};
      read(dir / "en.json", s.fallback);
      if (!language.empty() && language != "en") {
        read(dir / (language + ".json"), s.active);
      }
      return s;
    }
  } // namespace

  void setLanguageProvider(std::function<std::string()> provider) { g_languageProvider = std::move(provider); }

  std::string lookup(std::string_view key, std::span<const i18n::detail::Pair> args) {
    const Loaded& s = loaded();
    auto text = s.active.find(key);
    if (!text.has_value()) {
      text = s.fallback.find(key);
      if (!text.has_value()) {
        return std::format("!!{}!!", key);
      }
    }
    return args.empty() ? std::string(*text) : i18n::detail::interpolate(*text, args);
  }

} // namespace strings
