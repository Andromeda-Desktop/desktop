#include "notification/verification_code.h"

#include "notification/notification.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <tuple>
#include <vector>

// How it decides, in order:
//  1. An origin-bound last line ("@example.com #123456", WICG sms-one-time-codes) is the code.
//  2. Candidates are code-shaped tokens: 4 to 8 digits; 2 to 4 equal digit groups of 2 to 4 joined by one space or
//     dash ("123 456", "1234-5678", "12 34 56"); a short capital prefix and digits ("G-123456" copies "123456");
//     4 to 8 letters and digits with at least one digit ("4KX9Q2", "ABC-123"); 4 to 8 capitals with no vowel ("FQKJW").
//  3. A candidate goes when it reads as something else: a year, a run of 9+ digits or unequal groups (phones,
//     accounts, dates), a neighbouring digit group, a currency before it, a decimal, time or domain around it, a
//     link or address, a masked card ("XX4821", "ending 4821"), an order, reference, room or amount word before it,
//     or a unit after it ("1500 points").
//  4. A candidate needs a code word near it (80 bytes either side). Strong words (OTP, verification, 2FA, one-time,
//     验证码 ...) always count; weak ones ("code", "PIN", "login", "código", "код" ...) do not count in promotion or
//     booking text, and "code" after "promo", "zip", "error" and the like is no code word. Letter-and-digit codes need
//     a strong word or a code word right before them ("code: AB12CD"); all-letter codes need the code word right
//     before them.
//  5. The candidate closest to its code word wins.
namespace {

  constexpr std::size_t kMaxText = 2048;
  constexpr std::size_t kWindow = 80;
  constexpr std::size_t kAnchorGap = 16;

  bool isDigit(char c) { return c >= '0' && c <= '9'; }
  bool isUpper(char c) { return c >= 'A' && c <= 'Z'; }
  bool isLower(char c) { return c >= 'a' && c <= 'z'; }
  bool isAlpha(char c) { return isUpper(c) || isLower(c); }
  bool isAlnum(char c) { return isDigit(c) || isAlpha(c); }
  char lower(char c) { return isUpper(c) ? static_cast<char>(c - 'A' + 'a') : c; }
  unsigned char byte(std::string_view s, std::size_t i) { return static_cast<unsigned char>(s[i]); }

  // Summary and body as one text; invisible characters some senders put inside codes are dropped, and no-break,
  // figure and thin spaces, tabs and carriage returns read as plain spaces.
  std::string normalize(std::string_view summary, std::string_view body) {
    std::string in;
    in.reserve(summary.size() + body.size() + 1);
    in.append(summary);
    in.push_back('\n');
    in.append(body);
    if (in.size() > kMaxText) {
      in.resize(kMaxText);
    }
    std::string out;
    out.reserve(in.size());
    for (std::size_t i = 0; i < in.size();) {
      const std::size_t left = in.size() - i;
      const unsigned char b0 = byte(in, i);
      if (left >= 2 && b0 == 0xC2 && byte(in, i + 1) == 0xA0) {
        out.push_back(' ');
        i += 2;
        continue;
      }
      if (left >= 3 && b0 == 0xE2) {
        const unsigned char b1 = byte(in, i + 1);
        const unsigned char b2 = byte(in, i + 2);
        if (b1 == 0x80 && (b2 == 0x87 || b2 == 0x89 || b2 == 0x8A || b2 == 0xAF)) {
          out.push_back(' ');
          i += 3;
          continue;
        }
        if ((b1 == 0x80 && b2 >= 0x8B && b2 <= 0x8D) || (b1 == 0x81 && (b2 == 0xA0 || b2 == 0xA3))) {
          i += 3;
          continue;
        }
      }
      if (left >= 3 && b0 == 0xEF && byte(in, i + 1) == 0xBB && byte(in, i + 2) == 0xBF) {
        i += 3;
        continue;
      }
      out.push_back(in[i] == '\t' || in[i] == '\r' ? ' ' : in[i]);
      ++i;
    }
    return out;
  }

  std::string lowerAscii(std::string_view s) {
    std::string out(s);
    std::ranges::transform(out, out.begin(), lower);
    return out;
  }

  bool contains(const auto& list, std::string_view word) { return std::ranges::find(list, word) != list.end(); }

  // ── code words ──────────────────────────────────────────────────────────────────────────────────────────────────

  enum class Strength : std::uint8_t { Weak, Strong };
  struct Keyword {
    std::string_view text; // lower case where the script has case; Cyrillic is listed in both cases
    Strength strength;
  };

  constexpr auto kKeywords = std::to_array<Keyword>({
      // English
      {"otp", Strength::Strong},
      {"one-time", Strength::Strong},
      {"one time", Strength::Strong},
      {"verification", Strength::Strong},
      {"verify", Strength::Strong},
      {"authentication", Strength::Strong},
      {"authenticate", Strength::Strong},
      {"2fa", Strength::Strong},
      {"mfa", Strength::Strong},
      {"two-factor", Strength::Strong},
      {"two factor", Strength::Strong},
      {"2-factor", Strength::Strong},
      {"two-step", Strength::Strong},
      {"two step", Strength::Strong},
      {"2-step", Strength::Strong},
      {"passcode", Strength::Strong},
      {"security code", Strength::Strong},
      {"login code", Strength::Strong},
      {"sign-in code", Strength::Strong},
      {"sign in code", Strength::Strong},
      {"auth code", Strength::Strong},
      {"code", Strength::Weak},
      {"pin", Strength::Weak},
      {"password", Strength::Weak},
      {"login", Strength::Weak},
      {"log in", Strength::Weak},
      {"log-in", Strength::Weak},
      {"sign in", Strength::Weak},
      {"sign-in", Strength::Weak},
      {"signin", Strength::Weak},
      // Spanish, Portuguese, French, Italian, German, Dutch, Turkish, Polish, Indonesian, Vietnamese
      {"código de verificación", Strength::Strong},
      {"código de verificação", Strength::Strong},
      {"code de vérification", Strength::Strong},
      {"codice di verifica", Strength::Strong},
      {"bestätigungscode", Strength::Strong},
      {"sicherheitscode", Strength::Strong},
      {"verifizierungscode", Strength::Strong},
      {"einmalkennwort", Strength::Strong},
      {"einmalcode", Strength::Strong},
      {"verificatiecode", Strength::Strong},
      {"doğrulama kodu", Strength::Strong},
      {"kod weryfikacyjny", Strength::Strong},
      {"kode verifikasi", Strength::Strong},
      {"mã xác thực", Strength::Strong},
      {"mã xác minh", Strength::Strong},
      {"mã otp", Strength::Strong},
      {"código", Strength::Weak},
      {"codigo", Strength::Weak},
      {"clave", Strength::Weak},
      {"codice", Strength::Weak},
      {"mot de passe", Strength::Weak},
      {"kennwort", Strength::Weak},
      {"passwort", Strength::Weak},
      {"wachtwoord", Strength::Weak},
      {"kodu", Strength::Weak},
      {"kodunuz", Strength::Weak},
      {"şifre", Strength::Weak},
      {"kod", Strength::Weak},
      {"kode", Strength::Weak},
      // Russian, Hindi
      {"код подтверждения", Strength::Strong},
      {"Код подтверждения", Strength::Strong},
      {"одноразовый", Strength::Strong},
      {"Одноразовый", Strength::Strong},
      {"код", Strength::Weak},
      {"Код", Strength::Weak},
      {"пароль", Strength::Weak},
      {"Пароль", Strength::Weak},
      {"ओटीपी", Strength::Strong},
      {"सत्यापन कोड", Strength::Strong},
      {"कोड", Strength::Weak},
      // Chinese, Japanese, Korean
      {"验证码", Strength::Strong},
      {"驗證碼", Strength::Strong},
      {"校验码", Strength::Strong},
      {"校驗碼", Strength::Strong},
      {"认证码", Strength::Strong},
      {"認證碼", Strength::Strong},
      {"动态码", Strength::Strong},
      {"動態碼", Strength::Strong},
      {"动态密码", Strength::Strong},
      {"確認碼", Strength::Strong},
      {"确认码", Strength::Strong},
      {"認証コード", Strength::Strong},
      {"確認コード", Strength::Strong},
      {"認証番号", Strength::Strong},
      {"ワンタイム", Strength::Strong},
      {"인증번호", Strength::Strong},
      {"인증 번호", Strength::Strong},
      {"인증코드", Strength::Strong},
      {"인증 코드", Strength::Strong},
      {"コード", Strength::Weak},
      {"パスワード", Strength::Weak},
      {"密码", Strength::Weak},
      {"코드", Strength::Weak},
  });

  // A "code" after one of these is not a sign-in code ("promo code", "zip code", "error code").
  constexpr auto kCodeModifiers = std::to_array<std::string_view>({
      "promo", "promotional", "discount", "coupon", "voucher", "gift", "referral", "invite", "invitation", "zip",
      "postal", "pin", "area", "country", "dial", "source", "qr", "bar", "error", "status", "exit", "product",
      "tracking", "order", "booking", "reservation", "cheat", "color", "colour", "dress", "style", "offer", "sale",
      "redeem", "redemption", "reward", "rewards", "activation", "license", "licence", "serial", "tax", "hs", "sort",
      "swift", "ifsc", "bank", "branch", "airport", "station", "course", "class", "department", "item", "sku",
  });

  // Text with one of these is a promotion or a booking: weak code words count no more ("Use code SAVE20 for 20% off").
  constexpr auto kWeakBlockers = std::to_array<std::string_view>({
      "% off", "promo", "coupon", "discount", "voucher", "referral", "cashback", "giveaway", "flight", "booking",
      "reservation", "itinerary", "boarding", "check-in",
  });

  // Words that say what the number after them is: an order, an amount, a room, a phone, a date.
  constexpr auto kRejectBefore = std::to_array<std::string_view>({
      "order", "orders", "tracking", "track", "ref", "reference", "invoice", "ticket", "account", "acct", "booking",
      "pnr", "flight", "transaction", "txn", "case", "claim", "policy", "member", "customer", "phone", "call", "tel",
      "mobile", "fax", "ending", "ends", "card", "room", "gate", "seat", "bill", "receipt", "shipment", "parcel",
      "package", "awb", "rs", "inr", "usd", "eur", "gbp", "aud", "cad", "jpy", "cny", "amount", "total", "balance",
      "paid", "debited", "credited", "price", "cost", "model", "version", "build", "page", "step", "serial", "item",
      "sku", "extension", "ext", "apt", "suite", "unit", "floor", "zip", "postal", "pincode", "level", "chapter",
      "issue", "pr", "pull", "commit", "job", "run", "port", "vat", "gst", "tax",
  });
  // The same, but only as the word right before the number ("at 1430", "since 2019", "ID 448812").
  constexpr auto kRejectRightBefore = std::to_array<std::string_view>({
      "on", "at", "from", "of", "till", "until", "since", "id", "year", "date", "dated", "by", "for", "to",
  });
  // A code word right before the number ends the look back ("Apple ID code: 123456").
  constexpr auto kCodeWordsBefore = std::to_array<std::string_view>({
      "code", "codes", "otp", "pin", "passcode", "password", "tan", "verification",
  });

  // Fillers skipped when looking for the word before a number ("order no. 123456", "account number: 1234").
  constexpr auto kFillers = std::to_array<std::string_view>({"is", "no", "nr", "num", "number", "the", "your", "a"});

  // Units and amounts after a number ("1500 points", "2000 rupees").
  constexpr auto kRejectAfter = std::to_array<std::string_view>({
      "minutes", "minute", "mins", "min", "seconds", "second", "secs", "sec", "hours", "hour", "hrs", "hr", "days",
      "day", "weeks", "months", "years", "points", "pts", "km", "kg", "mb", "gb", "kb", "steps", "items", "people",
      "users", "followers", "likes", "views", "rs", "inr", "usd", "eur", "gbp", "dollars", "euros", "rupees", "am",
      "pm", "times", "words", "pages", "votes", "orders", "miles",
  });

  // Separators allowed between a code word and its code when the code must follow it directly ("code: AB12", "code
  // is「XY9Z」").
  constexpr auto kAnchorSeparators = std::to_array<std::string_view>({
      " ", ":", "-", "\"", "'", "(", "[", "=", "\n", "：", "「", "“", "«", "»", "是", "は",
  });
  constexpr auto kAnchorWords = std::to_array<std::string_view>({"is", "es", "ist", "est", "was", "e", "é"});

  struct Hit {
    std::size_t start = 0;
    std::size_t end = 0;
    Strength strength = Strength::Weak;
  };

  // The ASCII word ending at or before `end` (letters only), skipping spaces and punctuation before it; empty at a line
  // start or another number, whose word that is.
  std::string_view wordBefore(std::string_view low, std::size_t end, std::size_t& wordStart) {
    std::size_t i = end;
    while (i > 0 && !isAlpha(low[i - 1])) {
      if (low[i - 1] == '\n' || isDigit(low[i - 1])) {
        wordStart = i;
        return {};
      }
      --i;
    }
    const std::size_t stop = i;
    while (i > 0 && isAlpha(low[i - 1])) {
      --i;
    }
    wordStart = i;
    return low.substr(i, stop - i);
  }

  std::string_view wordAfter(std::string_view low, std::size_t begin) {
    std::size_t i = begin;
    while (i < low.size() && (low[i] == ' ' || low[i] == '-')) {
      ++i;
    }
    const std::size_t start = i;
    while (i < low.size() && isAlpha(low[i])) {
      ++i;
    }
    if (i == start && start < low.size() && low[start] == '%') {
      return "%";
    }
    return low.substr(start, i - start);
  }

  bool asciiBoundaryOk(std::string_view low, std::size_t start, std::size_t end) {
    if (start > 0 && isAlnum(low[start - 1]) && isAlnum(low[start])) {
      return false;
    }
    if (end < low.size() && isAlnum(low[end - 1]) && isAlpha(low[end])) {
      // One plural "s" is fine ("codes", "códigos").
      return low[end] == 's' && (end + 1 >= low.size() || !isAlpha(low[end + 1]));
    }
    return true;
  }

  std::vector<Hit> findCodeWords(std::string_view low) {
    bool weakBlocked = false;
    for (const std::string_view blocker : kWeakBlockers) {
      weakBlocked = weakBlocked || low.find(blocker) != std::string_view::npos;
    }
    std::vector<Hit> hits;
    for (const Keyword& keyword : kKeywords) {
      if (keyword.strength == Strength::Weak && weakBlocked) {
        continue;
      }
      for (std::size_t at = low.find(keyword.text); at != std::string_view::npos; at = low.find(keyword.text, at + 1)) {
        const std::size_t end = at + keyword.text.size();
        if (!asciiBoundaryOk(low, at, end)) {
          continue;
        }
        if (keyword.strength == Strength::Weak) {
          std::size_t wordStart = 0;
          if (contains(kCodeModifiers, wordBefore(low, at, wordStart))) {
            continue;
          }
          if (keyword.text == "pin" && wordAfter(low, end) == "code") {
            continue; // an Indian postal code
          }
        }
        hits.push_back({.start = at, .end = end, .strength = keyword.strength});
      }
    }
    return hits;
  }

  // ── code-shaped tokens ──────────────────────────────────────────────────────────────────────────────────────────

  enum class Kind : std::uint8_t { Digits, Alnum, Letters };
  struct Candidate {
    std::size_t start = 0;
    std::size_t end = 0;
    Kind kind = Kind::Digits;
    std::string code;
  };

  bool allDigits(std::string_view s) { return !s.empty() && std::ranges::all_of(s, isDigit); }
  bool allUpper(std::string_view s) { return !s.empty() && std::ranges::all_of(s, isUpper); }

  bool hasLowerRun(std::string_view s, std::size_t run) {
    std::size_t n = 0;
    for (const char c : s) {
      n = isLower(c) ? n + 1 : 0;
      if (n >= run) {
        return true;
      }
    }
    return false;
  }

  std::optional<Candidate> classify(std::string_view t, std::size_t start, std::size_t end,
                                    const std::vector<std::string_view>& groups, char separator) {
    const std::string_view whole = t.substr(start, end - start);
    std::size_t total = 0;
    bool digitsOnly = true;
    for (const std::string_view g : groups) {
      total += g.size();
      digitsOnly = digitsOnly && allDigits(g);
    }
    if (digitsOnly) {
      if (groups.size() == 1) {
        const std::string_view g = groups.front();
        if (g.size() < 4 || g.size() > 8) {
          return std::nullopt;
        }
        if (g.size() == 4 && (g.starts_with("19") || g.starts_with("20"))) {
          return std::nullopt; // a year
        }
        return Candidate{.start = start, .end = end, .kind = Kind::Digits, .code = std::string(g)};
      }
      const std::size_t len = groups.front().size();
      const bool even = std::ranges::all_of(groups, [len](std::string_view g) { return g.size() == len; });
      if (!even || len < 2 || len > 4 || groups.size() > 4 || total < 6 || total > 8) {
        return std::nullopt; // phone numbers, dates, account numbers
      }
      std::string code;
      for (const std::string_view g : groups) {
        code += g;
      }
      return Candidate{.start = start, .end = end, .kind = Kind::Digits, .code = std::move(code)};
    }
    if (groups.size() == 2 && separator == '-' && allUpper(groups[0]) && groups[0].size() <= 3 && allDigits(groups[1])
        && groups[1].size() >= 4 && groups[1].size() <= 8) {
      return Candidate{.start = start, .end = end, .kind = Kind::Digits, .code = std::string(groups[1])}; // "G-123456"
    }
    if (total < 4 || total > 8 || separator == ' ') {
      return std::nullopt;
    }
    const bool hasDigit = std::ranges::any_of(whole, isDigit);
    const bool hasLower = std::ranges::any_of(whole, isLower);
    if (hasLowerRun(whole, 3) || (groups.size() > 1 && hasLower)) {
      return std::nullopt; // words ("covid19", "user123", "sign-in")
    }
    if (whole.size() >= 2 && lower(whole[0]) == 'x' && lower(whole[1]) == 'x') {
      return std::nullopt; // a masked number ("XX4821")
    }
    if (hasDigit) {
      return Candidate{.start = start, .end = end, .kind = Kind::Alnum, .code = std::string(whole)};
    }
    // All-letter codes (Steam's "FQKJW") come from alphabets without vowels; a capital word ("EXPIRED") has some.
    if (!hasLower && std::ranges::none_of(whole, [](char c) { return std::string_view("AEIOU").contains(c); })) {
      return Candidate{.start = start, .end = end, .kind = Kind::Letters, .code = std::string(whole)};
    }
    return std::nullopt;
  }

  bool endsWithAny(std::string_view s, std::initializer_list<std::string_view> tails) {
    return std::ranges::any_of(tails, [s](std::string_view tail) { return s.ends_with(tail); });
  }

  std::size_t digitRunBefore(std::string_view t, std::size_t end) {
    std::size_t n = 0;
    while (end > n && isDigit(t[end - n - 1])) {
      ++n;
    }
    return n;
  }

  std::size_t digitRunAfter(std::string_view t, std::size_t begin) {
    std::size_t n = 0;
    while (begin + n < t.size() && isDigit(t[begin + n])) {
      ++n;
    }
    return n;
  }

  // The text around a token says it is not a code: links, addresses, amounts, decimals, times, neighbouring digit
  // groups, and the words for orders, references, rooms, card endings and units.
  bool readsAsSomethingElse(std::string_view t, std::string_view low, const Candidate& c) {
    const std::size_t s = c.start;
    const std::size_t e = c.end;
    if (s > 0) {
      const char p = t[s - 1];
      if (std::string_view("@/#$+*_=&\\%~").find(p) != std::string_view::npos) {
        return true;
      }
      if (p == '.' && s >= 2 && isAlnum(t[s - 2])) {
        return true; // a domain, file name or decimal
      }
      if ((p == ',' || p == ':') && s >= 2 && isDigit(t[s - 2])) {
        return true; // "1,500", "12:3045"
      }
      std::string_view before = t.substr(0, s);
      if (before.ends_with(' ')) {
        before.remove_suffix(1);
      }
      if (endsWithAny(before, {"$", "€", "£", "¥", "₹", "₩", "₽", "a/c", "A/C"})) {
        return true;
      }
      if (p == ' ' && digitRunBefore(t, s - 1) >= 3) {
        return true; // one part of a longer spaced number ("98765 43210")
      }
    }
    if (e < t.size()) {
      const char n = t[e];
      if (std::string_view("@/%_\\~").find(n) != std::string_view::npos) {
        return true;
      }
      if (e + 1 < t.size() && ((n == '.' && (isDigit(t[e + 1]) || isLower(t[e + 1])))
                               || ((n == ',' || n == ':') && isDigit(t[e + 1])))) {
        return true; // a decimal, domain or time; "482913.Valid" still reads as a sentence end
      }
      const std::string_view after = t.substr(e);
      if (after.starts_with("€") || after.starts_with(" €") || after.starts_with("$")) {
        return true;
      }
      if (n == ' ' && digitRunAfter(t, e + 1) >= 3) {
        return true;
      }
    }
    std::size_t cursor = s;
    for (int words = 0; words < 2;) {
      std::size_t wordStart = 0;
      const std::string_view word = wordBefore(low, cursor, wordStart);
      if (word.empty()) {
        break;
      }
      cursor = wordStart;
      if (contains(kFillers, word)) {
        continue;
      }
      if (contains(kCodeWordsBefore, word)) {
        break;
      }
      if (contains(kRejectBefore, word) || (words == 0 && contains(kRejectRightBefore, word))) {
        return true;
      }
      ++words;
    }
    return contains(kRejectAfter, wordAfter(low, e));
  }

  std::vector<Candidate> findCandidates(std::string_view t, std::string_view low) {
    std::vector<Candidate> out;
    std::size_t i = 0;
    while (i < t.size()) {
      if (!isAlnum(t[i]) || (i > 0 && isAlnum(t[i - 1]))) {
        ++i;
        continue;
      }
      std::vector<std::string_view> groups;
      std::size_t j = i;
      while (j < t.size() && isAlnum(t[j])) {
        ++j;
      }
      groups.push_back(t.substr(i, j - i));
      char separator = 0;
      while (j + 1 < t.size() && (t[j] == '-' || t[j] == ' ') && isAlnum(t[j + 1])
             && (separator == 0 || separator == t[j])) {
        std::size_t k = j + 1;
        while (k < t.size() && isAlnum(t[k])) {
          ++k;
        }
        const std::string_view next = t.substr(j + 1, k - j - 1);
        if (t[j] == ' ') {
          // Only short digit groups join over a space ("123 456"); words never do.
          const std::string_view prev = groups.back();
          if (!allDigits(prev) || !allDigits(next) || prev.size() < 2 || prev.size() > 4 || next.size() < 2
              || next.size() > 4) {
            break;
          }
        }
        separator = t[j];
        groups.push_back(next);
        j = k;
      }
      if (auto candidate = classify(t, i, j, groups, separator);
          candidate.has_value() && !readsAsSomethingElse(t, low, *candidate)) {
        out.push_back(std::move(*candidate));
      }
      i = j;
    }
    return out;
  }

  // ── matching ────────────────────────────────────────────────────────────────────────────────────────────────────

  std::size_t distance(const Hit& hit, const Candidate& c) {
    if (hit.end <= c.start) {
      return c.start - hit.end;
    }
    if (hit.start >= c.end) {
      return hit.start - c.end;
    }
    return 0;
  }

  // The code word stands right before the code, with only separators and "is" between them.
  bool anchored(std::string_view low, const Hit& hit, const Candidate& c) {
    if (hit.end > c.start || c.start - hit.end > kAnchorGap) {
      return false;
    }
    std::string_view between = low.substr(hit.end, c.start - hit.end);
    while (!between.empty()) {
      const auto separator = std::ranges::find_if(kAnchorSeparators, [between](std::string_view s) {
        return between.starts_with(s);
      });
      if (separator != kAnchorSeparators.end()) {
        between.remove_prefix(separator->size());
        continue;
      }
      const auto word = std::ranges::find_if(kAnchorWords, [between](std::string_view w) {
        return between.starts_with(w) && (between.size() == w.size() || !isAlpha(between[w.size()]));
      });
      if (word == kAnchorWords.end()) {
        return false;
      }
      between.remove_prefix(word->size());
    }
    return true;
  }

  // "@example.com #123456" (optionally " @embedded.example") as the last line.
  std::optional<VerificationCode> originBound(std::string_view t) {
    while (!t.empty() && (t.back() == '\n' || t.back() == ' ')) {
      t.remove_suffix(1);
    }
    const std::size_t lineStart = t.rfind('\n');
    std::string_view line = lineStart == std::string_view::npos ? t : t.substr(lineStart + 1);
    if (!line.starts_with('@')) {
      return std::nullopt;
    }
    const std::size_t hash = line.find(" #");
    if (hash == std::string_view::npos || hash < 2 || line.substr(1, hash - 1).find(' ') != std::string_view::npos) {
      return std::nullopt;
    }
    std::string_view code = line.substr(hash + 2);
    if (const std::size_t space = code.find(' '); space != std::string_view::npos) {
      if (!code.substr(space + 1).starts_with('@')) {
        return std::nullopt;
      }
      code = code.substr(0, space);
    }
    if (code.size() < 4 || code.size() > 16 || !std::ranges::all_of(code, [](char c) { return isAlnum(c) || c == '-'; })) {
      return std::nullopt;
    }
    return VerificationCode{.code = std::string(code)};
  }

} // namespace

std::optional<VerificationCode> findVerificationCode(std::string_view summary, std::string_view body) {
  const std::string text = normalize(summary, body);
  if (auto bound = originBound(text); bound.has_value()) {
    return bound;
  }
  const std::string low = lowerAscii(text);
  const std::vector<Hit> hits = findCodeWords(low);
  if (hits.empty()) {
    return std::nullopt;
  }
  const std::vector<Candidate> candidates = findCandidates(text, low);
  const Candidate* best = nullptr;
  std::tuple<std::size_t, int, std::size_t> bestRank{};
  for (const Candidate& c : candidates) {
    std::optional<std::size_t> closest;
    for (const Hit& hit : hits) {
      const std::size_t d = distance(hit, c);
      if (d > kWindow) {
        continue;
      }
      const bool counts = c.kind == Kind::Digits || anchored(low, hit, c)
                          || (c.kind == Kind::Alnum && hit.strength == Strength::Strong);
      if (counts && (!closest.has_value() || d < *closest)) {
        closest = d;
      }
    }
    if (!closest.has_value()) {
      continue;
    }
    const std::tuple<std::size_t, int, std::size_t> rank{*closest, static_cast<int>(c.kind), c.start};
    if (best == nullptr || rank < bestRank) {
      best = &c;
      bestRank = rank;
    }
  }
  if (best == nullptr) {
    return std::nullopt;
  }
  return VerificationCode{.code = best->code};
}

std::optional<VerificationCode> notificationVerificationCode(const Notification& notification) {
  if (notification.hideContent) {
    return std::nullopt;
  }
  for (std::size_t i = 0; i + 1 < notification.actions.size(); i += 2) {
    if (lowerAscii(notification.actions[i + 1]).find("copy") != std::string::npos) {
      return std::nullopt;
    }
  }
  return findVerificationCode(notification.summary, notification.body);
}
