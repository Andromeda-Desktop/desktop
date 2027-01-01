#pragma once

#include <map>
#include <memory>
#include <string>
#include <string_view>

typedef struct _PangoContext PangoContext;

// Pango searches every installed font for each new size or axis value, which takes longer than a frame has: a clock
// that is resized or reshaped asks for a new one each frame. A family whose look keeps changing gets a font map of its
// own files here, under the same fontconfig rules, so it finds the same fonts at once.
class FamilyFonts {
public:
  FamilyFonts();
  ~FamilyFonts();
  FamilyFonts(const FamilyFonts&) = delete;
  FamilyFonts& operator=(const FamilyFonts&) = delete;

  // `shared`: the context every other text is laid out with. Returns it unless `family` has its own map and holds all
  // of `text`. `look`: what the search depends on besides the family.
  [[nodiscard]] PangoContext* contextFor(
      PangoContext* shared, const std::string& family, const std::string& look, std::string_view text
  );
  // The installed fonts or the context's settings changed.
  void clear();
  // Drops the fonts that nothing uses now.
  void trim();

private:
  struct Family;
  std::map<std::string, std::unique_ptr<Family>, std::less<>> m_families;
};
