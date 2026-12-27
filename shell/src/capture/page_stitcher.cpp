#include "capture/page_stitcher.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <numeric>
#include <optional>
#include <utility>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace page_stitcher {
  namespace {

    constexpr int kMinOverlapFloor = 24;
    constexpr int kMinOverlapCap = 64;
    // Rows with content that must agree before a shift counts, or before rows count as repeating.
    constexpr int kProofRows = 8;
    constexpr int kRepeatRows = 4;
    // A shift is clearly worse than another when it misses this many times as much and a large cursor more.
    constexpr int kWorseFactor = 3;
    constexpr int kCursorPixels = 96;
    // At most one part in this many of an overlap may change in place.
    constexpr int kPatchPart = 8;
    constexpr int kResampleTolerance = 12;
    constexpr int kEdgeStep = 32;
    // Resampled: at most one missed pixel for this many edge pixels.
    constexpr int kEdgesPerMiss = 4;
    constexpr int kColumnGroups = 16;
    // Probe rows: these many at each end of the view, where short overlaps lie, and these many spread over it.
    constexpr int kEndProbes = 24;
    constexpr int kSpreadProbes = 48;
    // More places than this that look alike are not proven at all.
    constexpr int kMaxCandidates = 16;
    // Resampled: how far a block's sum may lie outside the two rows around it, per pixel, over its channels.
    constexpr int kSumTolerance = 9;
    // Rows whose pixel differences pick the row of a tolerant shift.
    constexpr std::size_t kPickRows = 192;
    // A bar holds something: at least this many of its rows differ from the row above.
    constexpr int kBarRows = 2;
    // Rows of a change with fewer unchanged rows than this between them are one place.
    constexpr int kPlaceGap = 3;
    // A scrollbar and its thumb lie this close to a side of the view at most.
    constexpr int kScrollbarColumns = 32;

    // Counts the separate places of a change among its rows, given in the order they lie in.
    struct Places {
      int count = 0;
      int last = 0;

      void add(int y) noexcept {
        count += count == 0 || y - last > kPlaceGap ? 1 : 0;
        last = y;
      }
    };

    using Rows = std::span<const std::uint8_t* const>;
    using Signatures = std::span<const RowSignature* const>;

    std::uint32_t pixelAt(const std::uint8_t* row, int x) noexcept {
      std::uint32_t value = 0;
      std::memcpy(&value, row + static_cast<std::size_t>(x) * 4U, sizeof(value));
      return value;
    }

#if defined(__SSE2__)
    __m128i load(const void* from) noexcept { return _mm_loadu_si128(static_cast<const __m128i*>(from)); }

    // Both halves of a sum of byte sums; a row's stay well within 32 bits.
    std::uint32_t total(__m128i sums) noexcept {
      return static_cast<std::uint32_t>(_mm_cvtsi128_si32(_mm_add_epi64(sums, _mm_srli_si128(sums, 8))));
    }
#endif

    // Counts the compared pixels of `a` with a channel more than `tolerance` outside the range that rows `b0` and `b1`
    // span there, and marks them in `out` unless it is null. Equal rows and tolerance 0 make it an exact comparison.
    int countOutside(
        const std::uint8_t* a, const std::uint8_t* b0, const std::uint8_t* b1, const std::uint32_t* mask, int width,
        int tolerance, std::uint8_t* out
    ) noexcept {
      int count = 0;
      int x = 0;
#if defined(__SSE2__)
      const __m128i limit = _mm_set1_epi8(static_cast<char>(tolerance));
      __m128i sames = _mm_setzero_si128(); // minus the equal pixels, per lane
      for (; x + 4 <= width; x += 4) {
        const std::size_t at = static_cast<std::size_t>(x) * 4U;
        const __m128i pa = load(a + at);
        const __m128i p0 = load(b0 + at);
        const __m128i p1 = load(b1 + at);
        const __m128i under = _mm_subs_epu8(_mm_min_epu8(p0, p1), pa);
        const __m128i over = _mm_subs_epu8(pa, _mm_max_epu8(p0, p1));
        const __m128i beyond = _mm_and_si128(_mm_subs_epu8(_mm_max_epu8(under, over), limit), load(mask + x));
        const __m128i same = _mm_cmpeq_epi32(beyond, _mm_setzero_si128());
        sames = _mm_add_epi32(sames, same);
        if (out != nullptr) {
          const __m128i words = _mm_packs_epi32(same, same);
          const __m128i marks = _mm_andnot_si128(_mm_packs_epi16(words, words), _mm_set1_epi8(1));
          const int four = _mm_cvtsi128_si32(marks);
          std::memcpy(out + x, &four, sizeof(four));
        }
      }
      std::array<std::int32_t, 4> lanes{};
      _mm_storeu_si128(reinterpret_cast<__m128i*>(lanes.data()), sames);
      count = x + lanes[0] + lanes[1] + lanes[2] + lanes[3];
#endif
      for (; x < width; ++x) {
        const std::size_t at = static_cast<std::size_t>(x) * 4U;
        int worst = 0;
        for (std::size_t c = at; c < at + 4U; ++c) {
          worst = std::max({worst, std::min(b0[c], b1[c]) - a[c], a[c] - std::max(b0[c], b1[c])});
        }
        const bool differs = mask[x] != 0 && worst > tolerance;
        count += differs ? 1 : 0;
        if (out != nullptr) {
          out[x] = differs ? 1 : 0;
        }
      }
      return count;
    }

    // Sets columns[x] to all ones for each pixel in which the rows differ.
    void markColumns(const std::uint8_t* a, const std::uint8_t* b, int width, std::uint32_t* columns) noexcept {
      int x = 0;
#if defined(__SSE2__)
      for (; x + 4 <= width; x += 4) {
        const std::size_t at = static_cast<std::size_t>(x) * 4U;
        const __m128i same = _mm_cmpeq_epi32(load(a + at), load(b + at));
        const __m128i differs = _mm_andnot_si128(same, _mm_set1_epi32(-1));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(columns + x), _mm_or_si128(load(columns + x), differs));
      }
#endif
      for (; x < width; ++x) {
        columns[x] |= pixelAt(a, x) != pixelAt(b, x) ? ~0U : 0U;
      }
    }

    // Adds to each sum the channel differences between `a` and its row, over the compared pixels.
    void addDifferences(
        const std::uint8_t* a, const std::array<const std::uint8_t*, 3>& rows, const std::uint32_t* mask, int width,
        std::array<std::uint64_t, 3>& sums
    ) noexcept {
      std::size_t i = 0;
      const std::size_t bytes = static_cast<std::size_t>(width) * 4U;
      const auto* channels = reinterpret_cast<const std::uint8_t*>(mask);
#if defined(__SSE2__)
      __m128i parts[3] = {_mm_setzero_si128(), _mm_setzero_si128(), _mm_setzero_si128()};
      for (; i + 16 <= bytes; i += 16) {
        const __m128i keep = load(channels + i);
        const __m128i mine = _mm_and_si128(load(a + i), keep);
        for (std::size_t n = 0; n < 3; ++n) {
          parts[n] = _mm_add_epi64(parts[n], _mm_sad_epu8(mine, _mm_and_si128(load(rows[n] + i), keep)));
        }
      }
      for (std::size_t n = 0; n < 3; ++n) {
        sums[n] += total(parts[n]);
      }
#endif
      for (; i < bytes; ++i) {
        for (std::size_t n = 0; n < 3; ++n) {
          const int apart = std::max(a[i], rows[n][i]) - std::min(a[i], rows[n][i]);
          sums[n] += static_cast<std::uint8_t>(apart) & channels[i];
        }
      }
    }

    // Signature blocks: equal widths of columns, a whole number of 16 bytes, the last one narrower.
    int blockWidthFor(int width) noexcept { return ((width + kSignatureBlocks - 1) / kSignatureBlocks + 3) / 4 * 4; }

    // Equal rows have equal hashes; different rows practically never. One pass over the row gives the hash and the
    // block sums.
    RowSignature signRow(const std::uint8_t* row, int width) noexcept {
      RowSignature signature;
      const std::size_t bytes = static_cast<std::size_t>(width) * 4U;
      const std::size_t blockBytes = static_cast<std::size_t>(blockWidthFor(width)) * 4U;
      std::array<std::uint64_t, 4> lanes{1, 2, 3, 4};
#if defined(__SSE2__)
      // Every 16 bytes are mixed with a key of their own place, so that the order counts.
      const __m128i step = _mm_set1_epi32(static_cast<int>(0x9E3779B9U));
      __m128i key = _mm_set_epi32(0x243F6A88, 0x05A308D3, 0x13198A2E, 0x03707344);
      // Two sums taken in turn, so that one does not wait for the other.
      __m128i next = _mm_set_epi64x(1, 2);
      __m128i other = _mm_set_epi64x(3, 4);
      for (std::size_t at = 0, b = 0; at < bytes; ++b) {
        const std::size_t end = std::min(bytes, at + blockBytes);
        __m128i sums = _mm_setzero_si128();
        for (; at < end; at += 16) {
          __m128i data;
          if (at + 16 <= end) {
            data = load(row + at);
          } else {
            std::array<std::uint8_t, 16> rest{};
            std::memcpy(rest.data(), row + at, end - at);
            data = load(rest.data());
          }
          sums = _mm_add_epi64(sums, _mm_sad_epu8(data, _mm_setzero_si128()));
          const __m128i keyed = _mm_xor_si128(data, key);
          const __m128i product = _mm_mul_epu32(keyed, _mm_shuffle_epi32(keyed, _MM_SHUFFLE(2, 3, 0, 1)));
          next = _mm_add_epi64(next, _mm_add_epi64(product, _mm_shuffle_epi32(data, _MM_SHUFFLE(1, 0, 3, 2))));
          key = _mm_add_epi32(key, step);
          std::swap(next, other);
        }
        at = end;
        signature.sums[b] = total(sums);
      }
      _mm_storeu_si128(reinterpret_cast<__m128i*>(lanes.data()), next);
      _mm_storeu_si128(reinterpret_cast<__m128i*>(lanes.data() + 2), other);
#else
      for (std::size_t at = 0; at < bytes; ++at) {
        signature.sums[at / blockBytes] += row[at];
      }
      for (std::size_t at = 0; at < bytes; at += 32) {
        std::array<std::uint64_t, 4> words{};
        std::memcpy(words.data(), row + at, std::min<std::size_t>(32, bytes - at));
        for (std::size_t lane = 0; lane < lanes.size(); ++lane) {
          lanes[lane] = (lanes[lane] ^ words[lane]) * 1099511628211ULL;
          lanes[lane] ^= lanes[lane] >> 29U;
        }
      }
#endif
      signature.hash = 14695981039346656037ULL;
      for (const std::uint64_t lane : lanes) {
        signature.hash = (signature.hash ^ lane) * 1099511628211ULL;
        signature.hash ^= signature.hash >> 31U;
      }
      return signature;
    }

    // Whether a row can be the same row as before but for a cursor or a scrollbar thumb, both within one block.
    bool staysButForOneBlock(const RowSignature& now, const RowSignature& before) noexcept {
      int differing = 0;
      for (std::size_t b = 0; b < now.sums.size(); ++b) {
        differing += now.sums[b] != before.sums[b] ? 1 : 0;
      }
      return differing == 1;
    }

    // Marks the columns in which any of the row pairs differ, leaving out those marked in `skip`. A marked column is
    // not read again for long.
    template <typename Pairs>
    void markAnyColumns(
        int rows, int width, const std::uint32_t* skip, const Pairs& pair, std::vector<std::uint32_t>& columns
    ) {
      std::vector<std::pair<int, int>> open; // runs of columns still to be read
      const auto reopen = [&] {
        open.clear();
        for (int x = 0, from = -1; x <= width; ++x) {
          const bool wanted =
              x < width && columns[static_cast<std::size_t>(x)] == 0 && (skip == nullptr || skip[x] == 0);
          if (wanted && from < 0) {
            from = x;
          } else if (!wanted && from >= 0) {
            open.emplace_back(from, x);
            from = -1;
          }
        }
      };
      reopen();
      for (int y = 0, read = 0; y < rows && !open.empty(); ++y) {
        const auto [a, b] = pair(y);
        if (a == nullptr) {
          continue;
        }
        for (const auto& [from, to] : open) {
          const std::size_t at = static_cast<std::size_t>(from) * 4U;
          markColumns(a + at, b + at, to - from, columns.data() + from);
        }
        if (++read % 32 == 0) {
          reopen();
        }
      }
    }

    // The two vote loops run over every body row: flat and restrict, so that the compiler vectorizes them.
    void voteEqual(
        const std::uint32_t* __restrict keys, std::uint32_t key, std::uint16_t* __restrict votes, int from, int to
    ) noexcept {
      for (int r = from; r < to; ++r) {
        votes[r] = static_cast<std::uint16_t>(votes[r] + (keys[r] == key ? 1 : 0));
      }
    }

    // A row lies between two body rows, or a body row between it and the picture row below it.
    void voteBetween(
        const std::int32_t* __restrict low, const std::uint32_t* __restrict span, const std::int32_t* __restrict sums,
        std::int32_t value, std::int32_t reverseLow, std::uint32_t reverseSpan, std::uint16_t* __restrict votes,
        int from, int to
    ) noexcept {
      for (int r = from; r < to; ++r) {
        const bool between = static_cast<std::uint32_t>(value - low[r]) <= span[r];
        const bool reversed = static_cast<std::uint32_t>(sums[r + 1] - reverseLow) <= reverseSpan;
        votes[r] = static_cast<std::uint16_t>(votes[r] + (between || reversed ? 1 : 0));
      }
    }

    // Exact: pixels are equal. Resampled: one side was scrolled by part of a pixel, so that its rows lie between two
    // neighbouring rows of the other.
    enum class Mode : std::uint8_t { Exact, Resampled };
    enum class Verdict : std::uint8_t { None, Ambiguous, Found };

    // How view row y of a picture lies on body row `lastTop + shift + y`.
    struct Fit {
      int shift = 0;
      int fixedTop = 0; // rows at the view's ends that this shift shows to stay in place
      int fixedBottom = 0;
      int from = 0; // view rows [from, to) overlap the body
      int to = 0;
      int missed = 0;              // pixels that the shift does not explain
      std::vector<int> forgiven{}; // view rows that hold them
      std::vector<int> dropped{};  // columns whose misses do not count
      int places = 0;              // separate places down the view that miss in those, away from the sides
      bool proven = false;
      std::array<std::uint64_t, 3> rowSums{}; // resampled: pixel differences at a row less, this shift, a row more
    };

    // A shift that the signatures allow.
    struct Candidate {
      int shift = 0;
      int missShare = 0; // probe rows that speak against it, per thousand
      std::uint64_t residual = 0;
    };

    // The rows a picture is matched against: the page body, and where the last picture left its view on it.
    struct Reference {
      Rows body;
      Signatures bodySignatures;
      int lastTop = 0;
      int viewRows = 0; // of the whole scrolling view, the rows under bars included
    };

    // Looks for the one shift that places a picture's scrolling view on the page body.
    class Matcher {
    public:
      Matcher(Rows view, Signatures signatures, const Reference& reference, int width)
          : m_view(view), m_signatures(signatures), m_body(reference.body), m_bodySignatures(reference.bodySignatures),
            m_lastTop(reference.lastTop), m_width(width), m_rows(static_cast<int>(view.size())),
            m_viewRows(reference.viewRows), m_narrow(width / 20),
            m_minOverlap(std::min(m_rows - 1, std::clamp(m_rows / 8, kMinOverlapFloor, kMinOverlapCap))),
            m_margin(std::clamp(width / 2, 16, kCursorPixels)), m_blockWidth(blockWidthFor(width)),
            m_blocks((width + m_blockWidth - 1) / m_blockWidth), m_rowBytes(static_cast<std::size_t>(width) * 4U),
            m_all(static_cast<std::size_t>(width), ~0U), m_mask(static_cast<std::size_t>(width), 0U),
            m_marks(static_cast<std::size_t>(width)), m_side(std::min(m_narrow, kScrollbarColumns)) {
        findStaticRows();
        // A column that is the same in place says nothing about movement, and a side column must not speak against it.
        using Pair = std::pair<const std::uint8_t*, const std::uint8_t*>;
        markAnyColumns(
            m_rows, m_width, nullptr,
            [&](int y) {
              const int at = m_lastTop + y;
              return onPage(at) && m_bodySignatures[at]->hash != m_signatures[y]->hash ? Pair(m_view[y], m_body[at])
                                                                                       : Pair(nullptr, nullptr);
            },
            m_mask
        );
        m_changed = static_cast<int>(std::ranges::count_if(m_mask, [](std::uint32_t m) { return m != 0; }));
      }

      // Only a column as narrow as a cursor or a scrollbar thumb differs from the last picture.
      [[nodiscard]] bool nothingMoved() const noexcept { return m_changed <= m_narrow; }

      // That narrow change comes again further down the view, away from the sides where a scrollbar may be: it is no
      // cursor, but may be content, like a number on each line of a table.
      [[nodiscard]] bool changeRecurs() const {
        if (m_changed == 0) {
          return false;
        }
        std::vector<std::uint32_t> inner = m_mask;
        std::fill_n(inner.begin(), m_side, 0U);
        std::fill_n(inner.end() - m_side, m_side, 0U);
        Places places;
        for (int y = 0; y < m_rows && places.count < 2; ++y) {
          const int at = m_lastTop + y;
          if (onPage(at)
              && m_bodySignatures[at]->hash != m_signatures[y]->hash
              && countOutside(m_view[y], m_body[at], m_body[at], inner.data(), m_width, 0, nullptr) > 0) {
            places.add(y);
          }
        }
        return places.count >= 2;
      }

      // Which of the unchanged columns hold content.
      void markVaryingColumns() {
        m_varies.assign(static_cast<std::size_t>(m_width), 0U);
        using Pair = std::pair<const std::uint8_t*, const std::uint8_t*>;
        markAnyColumns(
            m_staticBottom - m_staticTop - 1, m_width, m_mask.data(),
            [&](int i) {
              const int y = m_staticTop + 1 + i;
              return m_signatures[y]->hash != m_signatures[y - 1]->hash ? Pair(m_view[y], m_view[y - 1])
                                                                        : Pair(nullptr, nullptr);
            },
            m_varies
        );
      }

      // More than a quarter of the width holds content that stays while the page moves as `fit` says. Unchanged
      // content that the move explains as well, like the same words on every line, scrolls with the page.
      [[nodiscard]] bool fixedColumnsTooWide(Mode mode, const Fit& fit) {
        std::vector<std::uint32_t> still(static_cast<std::size_t>(m_width), 0U);
        for (std::size_t x = 0; x < still.size(); ++x) {
          still[x] = m_mask[x] == 0 && m_varies[x] != 0 ? ~0U : 0U;
        }
        if (std::ranges::all_of(still, [](std::uint32_t s) { return s == 0; })) {
          return false;
        }
        std::vector<std::uint8_t> stays(static_cast<std::size_t>(m_width), 0);
        std::vector<std::uint8_t> forgiven(static_cast<std::size_t>(m_rows), 0);
        for (const int y : fit.forgiven) {
          forgiven[static_cast<std::size_t>(y)] = 1;
        }
        const int extra = mode == Mode::Resampled ? 1 : 0;
        const std::vector<std::uint32_t> mask = std::exchange(m_mask, still);
        for (int y = fit.from; y < fit.to; ++y) {
          const int r = m_lastTop + fit.shift + y;
          if (forgiven[static_cast<std::size_t>(y)] == 0
              && compare(mode, m_view[y], m_body[r], m_body[r + extra], m_view[std::min(y + 1, m_rows - 1)]) != 0) {
            for (std::size_t x = 0; x < stays.size(); ++x) {
              stays[x] |= m_marks[x];
            }
          }
        }
        m_mask = mask;
        // Each run of unchanged columns counts from its first to its last column that stays.
        int fixed = 0;
        int first = -1;
        int last = -1;
        for (int x = 0; x <= m_width; ++x) {
          if (x < m_width && m_mask[static_cast<std::size_t>(x)] == 0) {
            if (stays[static_cast<std::size_t>(x)] != 0) {
              first = first < 0 ? x : first;
              last = x;
            }
          } else if (first >= 0) {
            fixed += last - first + 1;
            first = -1;
          }
        }
        return fixed * 4 > m_width;
      }

      // Found only when one shift is proven and every other shift with evidence is clearly worse.
      [[nodiscard]] Verdict search(Mode mode, Fit& best) {
        if (m_content.empty()) {
          measureContent();
          chooseBlocks();
        }
        auto candidates = findCandidates(mode);
        if ((!candidates || candidates->empty()) && useChangedBlocks()) {
          candidates = findCandidates(mode);
        }
        if (!candidates) {
          return Verdict::Ambiguous;
        }
        // Likeliest first, so that the best proven shift soon bounds the work on the others.
        std::ranges::sort(*candidates, {}, [](const Candidate& c) {
          return std::tuple(c.missShare, c.residual, c.shift);
        });
        // Neighbouring resampled shifts share a row, so they are one position.
        const int same = mode == Mode::Resampled ? 1 : 0;
        std::vector<Fit> fits;
        std::optional<int> close;
        // A winner misses no more than `proof`. Once one is proven, a shift that misses more than kWorseFactor times as
        // much can neither win nor speak against it, so its rows are not read to the end.
        const std::int64_t proof = static_cast<std::int64_t>(m_rows) * m_width / kPatchPart;
        std::int64_t least = -1;
        std::vector<int> unread; // given up while there was no winner yet
        for (const Candidate& candidate : *candidates) {
          const int shift = candidate.shift;
          const auto fit = evaluate(mode, shift, least < 0 ? proof : rivalBound(least));
          if (!fit) {
            if (least < 0) {
              unread.push_back(shift);
            }
            continue;
          }
          // Nothing can be clearly better than two different positions that both miss next to nothing.
          if (fit->missed < m_margin) {
            if (close && std::abs(shift - *close) > 2 * same) {
              return Verdict::Ambiguous;
            }
            close = close.value_or(shift);
          }
          if (fit->proven && (least < 0 || fit->missed < least)) {
            least = fit->missed;
            best = *fit;
          }
          fits.push_back(*fit);
        }
        if (least < 0) {
          return Verdict::None;
        }
        // Something that stays in the view shows in two places at most, where it is and where the page had it. A match
        // that leaves more unexplained in narrow columns is not the page.
        if (best.places > 2) {
          return Verdict::Ambiguous;
        }
        if (rivalBound(least) > proof) {
          for (const int shift : unread) {
            if (const auto fit = evaluate(mode, shift, rivalBound(least))) {
              fits.push_back(*fit);
            }
          }
        }
        for (const Fit& fit : fits) {
          if (std::abs(fit.shift - best.shift) > same && fit.missed < rivalBound(best.missed)) {
            return Verdict::Ambiguous;
          }
        }
        if (best.shift != 0 && repeats(mode, best)) {
          return Verdict::Ambiguous;
        }
        if (mode == Mode::Resampled) {
          const int shift = best.shift;
          if (!pickRow(best)) {
            return Verdict::Ambiguous;
          }
          // Fixed rows and overlap belong to a shift: the row beside has its own.
          if (best.shift != shift) {
            frameRows(mode, best);
          }
        }
        return Verdict::Found;
      }

    private:
      // Another position that misses less than this is not clearly worse than one that misses `missed`.
      [[nodiscard]] std::int64_t rivalBound(std::int64_t missed) const noexcept {
        return kWorseFactor * missed + m_margin;
      }

      // What a shift fails to explain, without the worst columns.
      struct Misses {
        std::vector<int> columns;
        int pixels = 0;
        std::vector<int> badRows; // view rows that hold them
        std::vector<int> dropped; // the worst columns that held misses
        int places = 0;
        int contentRows = 0;
        int span = 0; // from the first such row to the last
        std::array<std::uint64_t, 3> rowSums{};
      };

      [[nodiscard]] bool onPage(int at) const noexcept { return at >= 0 && at < static_cast<int>(m_body.size()); }

      // Counts the compared pixels of picture row `a` that reference rows `b0` (and `b1`) do not explain, and marks
      // them in m_marks when there are any. Resampled, either `a` lies between the two reference rows, or `b1` lies
      // between `a` and the picture row `below` it.
      int compare(
          Mode mode, const std::uint8_t* a, const std::uint8_t* b0, const std::uint8_t* b1,
          const std::uint8_t* below = nullptr
      ) {
        if (std::memcmp(a, b0, m_rowBytes) == 0) {
          return 0;
        }
        if (mode == Mode::Exact) {
          return countOutside(a, b0, b0, m_mask.data(), m_width, 0, m_marks.data());
        }
        // Most rows are explained, so they are only counted first.
        const int count = countOutside(a, b0, b1, m_mask.data(), m_width, kResampleTolerance, nullptr);
        if (count == 0) {
          return 0;
        }
        if (below != nullptr) {
          const int reverse = countOutside(b1, a, below, m_mask.data(), m_width, kResampleTolerance, m_marks.data());
          if (reverse < count) {
            return reverse;
          }
        }
        return countOutside(a, b0, b1, m_mask.data(), m_width, kResampleTolerance, m_marks.data());
      }

      // The runs of rows at the view's ends that stay: together they differ from the last picture in no more columns
      // than a cursor is wide. A number that differs from line to line soon takes more.
      void findStaticRows() {
        std::vector<std::uint8_t> differing; // columns in which a row of the run differs
        int columns = 0;
        const auto stays = [&](int y) {
          const int at = m_lastTop + y;
          if (!onPage(at)) {
            return false;
          }
          if (m_bodySignatures[at]->hash == m_signatures[y]->hash
              || countOutside(m_view[y], m_body[at], m_body[at], m_all.data(), m_width, 0, m_marks.data()) == 0) {
            return true;
          }
          for (std::size_t x = 0; x < differing.size(); ++x) {
            columns += m_marks[x] != 0 && differing[x] == 0 ? 1 : 0;
            differing[x] |= m_marks[x];
          }
          return columns <= m_narrow;
        };
        const auto newRun = [&] {
          differing.assign(static_cast<std::size_t>(m_width), 0);
          columns = 0;
        };
        // Bounded to half the view each, so that some rows are always left to search with.
        newRun();
        while (m_staticTop < m_rows / 2 && stays(m_staticTop)) {
          ++m_staticTop;
        }
        newRun();
        m_staticBottom = m_rows;
        while (m_staticBottom > m_rows - m_rows / 2 && stays(m_staticBottom - 1)) {
          --m_staticBottom;
        }
      }

      // A content row differs from the row above it in the compared columns.
      void measureContent() {
        m_content.assign(static_cast<std::size_t>(m_rows), 0);
        m_contentRows.assign(static_cast<std::size_t>(m_rows) + 1U, 0);
        // Where no column left out varies from row to row, the hashes tell.
        m_hashesTell = std::ranges::all_of(m_varies, [](std::uint32_t v) { return v == 0; });
        for (int y = 0; y < m_rows; ++y) {
          const auto i = static_cast<std::size_t>(y);
          m_content[i] = y > 0
                  && m_signatures[y]->hash != m_signatures[y - 1]->hash
                  && (m_hashesTell || compare(Mode::Exact, m_view[y], m_view[y - 1], m_view[y - 1]) != 0)
              ? 1
              : 0;
          m_contentRows[i + 1] = m_contentRows[i] + m_content[i];
        }
      }

      // Signatures are compared on the blocks that hold no unchanged content. The outermost, where scrollbars are, only
      // count in the proof on the pixels.
      void chooseBlocks() {
        const int skipped = (m_narrow + m_blockWidth - 1) / m_blockWidth;
        for (int b = 0; b < m_blocks; ++b) {
          const int from = b * m_blockWidth;
          const int to = std::min(m_width, from + m_blockWidth);
          bool moving = true;
          bool whole = true;
          for (int x = from; x < to; ++x) {
            const bool masked = m_mask[static_cast<std::size_t>(x)] != 0;
            moving = moving && (masked || m_varies[static_cast<std::size_t>(x)] == 0);
            whole = whole && masked;
          }
          if (moving && b >= skipped && b < m_blocks - skipped) {
            m_used.push_back(b);
          }
          if (whole) {
            m_whole.push_back(b);
          }
        }
      }

      // Content that stays can reach into every block that shows the movement, like a rule under every line of a
      // table. This takes every block in which something changed instead; false when those are the ones in use.
      [[nodiscard]] bool useChangedBlocks() {
        const int skipped = (m_narrow + m_blockWidth - 1) / m_blockWidth;
        std::vector<int> changed;
        for (int b = skipped; b < m_blocks - skipped; ++b) {
          const int from = b * m_blockWidth;
          const int to = std::min(m_width, from + m_blockWidth);
          if (std::ranges::any_of(m_mask.begin() + from, m_mask.begin() + to, [](std::uint32_t m) { return m != 0; })) {
            changed.push_back(b);
          }
        }
        if (changed == m_used) {
          return false;
        }
        m_used = std::move(changed);
        return true;
      }

      // Edge pixels of a view row, per column group. An edge is a pixel that differs strongly from the one above it.
      struct Edges {
        std::array<int, kColumnGroups> groups{};
        int all = 0;
      };

      // Counted when first asked for.
      [[nodiscard]] const Edges& edgesOf(int y) {
        const auto i = static_cast<std::size_t>(y);
        if (m_edges.empty()) {
          m_edges.resize(static_cast<std::size_t>(m_rows));
        }
        std::optional<Edges>& known = m_edges[i];
        if (!known) {
          known.emplace();
          for (int g = 0; m_content[i] != 0 && g < kColumnGroups; ++g) {
            // Group g holds the columns with x * kColumnGroups / width == g.
            const int from = (g * m_width + kColumnGroups - 1) / kColumnGroups;
            const int to = ((g + 1) * m_width + kColumnGroups - 1) / kColumnGroups;
            const std::size_t at = static_cast<std::size_t>(from) * 4U;
            const std::uint8_t* above = m_view[y - 1] + at;
            const int inGroup =
                countOutside(m_view[y] + at, above, above, m_mask.data() + from, to - from, kEdgeStep, nullptr);
            known->groups[static_cast<std::size_t>(g)] = inGroup;
            known->all += inGroup;
          }
        }
        return *known;
      }

      // Rows that can prove a shift: with content, and with edges when the comparison tolerates. Only content rows are
      // looked at, at each end until enough are found.
      [[nodiscard]] std::vector<int> pickProbes(Mode mode) {
        std::vector<int> rows;
        for (int y = std::max(1, m_staticTop); y < m_staticBottom; ++y) {
          if (m_content[static_cast<std::size_t>(y)] != 0) {
            rows.push_back(y);
          }
        }
        const auto usable = [&](int y) { return mode == Mode::Exact || edgesOf(y).all > 0; };
        std::vector<int> picked;
        std::size_t top = 0;
        for (std::size_t found = 0; top < rows.size() && found < kEndProbes; ++top) {
          if (usable(rows[top])) {
            picked.push_back(rows[top]);
            ++found;
          }
        }
        std::size_t bottom = rows.size();
        std::vector<int> last;
        while (bottom > top && last.size() < kEndProbes) {
          if (usable(rows[--bottom])) {
            last.push_back(rows[bottom]);
          }
        }
        const std::size_t between = bottom - top;
        const std::size_t spread = std::min<std::size_t>(between, kSpreadProbes);
        for (std::size_t i = 0; i < spread; ++i) {
          const int y = rows[top + i * between / spread];
          if (usable(y)) {
            picked.push_back(y);
          }
        }
        picked.insert(picked.end(), last.rbegin(), last.rend());
        return picked;
      }

      // Weighted, so that rows with the same blocks in another order differ.
      [[nodiscard]] std::uint32_t key(const RowSignature& signature) const noexcept {
        std::uint32_t value = 0;
        for (const int b : m_used) {
          value += signature.sums[static_cast<std::size_t>(b)] * (2U * static_cast<std::uint32_t>(b) * 40503U + 1U);
        }
        return value;
      }

      [[nodiscard]] std::int32_t sum(const RowSignature& signature) const noexcept {
        std::uint32_t value = 0;
        for (const int b : m_used) {
          value += signature.sums[static_cast<std::size_t>(b)];
        }
        return static_cast<std::int32_t>(value);
      }

      [[nodiscard]] int blockPixels(int b) const noexcept { return std::min(m_blockWidth, m_width - b * m_blockWidth); }

      // Whether the blocks allow view row y to lie between body rows r and r + 1, or r + 1 between y and the row below
      // it, and how far from their middle it is.
      [[nodiscard]] std::optional<std::uint64_t> blocksAllow(int y, int r) const noexcept {
        const RowSignature& now = *m_signatures[y];
        const RowSignature& below = *m_signatures[std::min(y + 1, m_rows - 1)];
        const RowSignature& first = *m_bodySignatures[r];
        const RowSignature& second = *m_bodySignatures[r + 1];
        const auto side = [&](const RowSignature& middle, const RowSignature& one,
                              const RowSignature& other) -> std::optional<std::uint64_t> {
          std::uint64_t residual = 0;
          for (const int b : m_used) {
            const auto i = static_cast<std::size_t>(b);
            const auto value = static_cast<std::int64_t>(middle.sums[i]);
            const auto u = static_cast<std::int64_t>(one.sums[i]);
            const auto v = static_cast<std::int64_t>(other.sums[i]);
            const std::int64_t tolerance = static_cast<std::int64_t>(kSumTolerance) * blockPixels(b);
            if (value < std::min(u, v) - tolerance || value > std::max(u, v) + tolerance) {
              return std::nullopt;
            }
            residual += static_cast<std::uint64_t>(std::abs(2 * value - u - v));
          }
          return residual;
        };
        const auto forward = side(now, first, second);
        const auto backward = side(second, now, below);
        if (forward && backward) {
          return std::min(*forward, *backward);
        }
        return forward ? forward : backward;
      }

      // The shifts that enough probe rows allow. Empty when more places look alike than are worth proving.
      [[nodiscard]] std::optional<std::vector<Candidate>> findCandidates(Mode mode) {
        const std::vector<int> probes = pickProbes(mode);
        const int body = static_cast<int>(m_body.size());
        const int extra = mode == Mode::Resampled ? 1 : 0;
        // Offsets are body rows of view row 0.
        const int first = m_minOverlap - m_rows;
        const int last = body - m_minOverlap;
        std::vector<Candidate> candidates;
        if (last < first || probes.size() < static_cast<std::size_t>(kProofRows) || m_used.empty()) {
          return candidates;
        }
        const auto offsets = static_cast<std::size_t>(last - first) + 1U;
        std::vector<std::uint16_t> votes(offsets, 0);
        std::vector<int> eligible(offsets + 1U, 0);

        std::vector<std::uint32_t> keys;
        std::vector<std::int32_t> sums;
        std::vector<std::int32_t> low;
        std::vector<std::uint32_t> span;
        std::int32_t tolerance = 0;
        if (mode == Mode::Exact) {
          keys.reserve(m_body.size());
          for (const RowSignature* signature : m_bodySignatures) {
            keys.push_back(key(*signature));
          }
        } else {
          for (const int b : m_used) {
            tolerance += kSumTolerance * blockPixels(b);
          }
          sums.reserve(m_body.size());
          for (const RowSignature* signature : m_bodySignatures) {
            sums.push_back(sum(*signature));
          }
          for (std::size_t r = 0; r + 1 < sums.size(); ++r) {
            low.push_back(std::min(sums[r], sums[r + 1]) - tolerance);
            span.push_back(static_cast<std::uint32_t>(std::abs(sums[r] - sums[r + 1]) + 2 * tolerance));
          }
        }
        for (const int y : probes) {
          const int from = std::max(0, first + y);
          const int to = std::min(body - extra, last + y + 1);
          if (to <= from) {
            continue;
          }
          ++eligible[static_cast<std::size_t>(from - y - first)];
          --eligible[static_cast<std::size_t>(to - y - first)];
          // votes[r] below is the offset r - y. The base may lie before the array; every index used lies inside.
          std::uint16_t* base = votes.data() + (-y - first);
          if (mode == Mode::Exact) {
            voteEqual(keys.data(), key(*m_signatures[y]), base, from, to);
          } else {
            const std::int32_t value = sum(*m_signatures[y]);
            const std::int32_t below = sum(*m_signatures[std::min(y + 1, m_rows - 1)]);
            voteBetween(
                low.data(), span.data(), sums.data(), value, std::min(value, below) - tolerance,
                static_cast<std::uint32_t>(std::abs(value - below) + 2 * tolerance), base, from, to
            );
          }
        }

        // Exact, half of the probes may sit on something that changed in place. The tolerance forgives so much that a
        // resampled shift has to be allowed by three in four.
        const auto enough = [&](int count, int of) {
          return of >= kProofRows && (mode == Mode::Exact ? count * 2 >= of : count * 4 >= of * 3);
        };
        int places = 0;
        int running = 0;
        std::vector<Candidate> run; // neighbouring resampled shifts
        // Of a run, the shift in the middle of its rows is proven, and those further than a row from it.
        const auto endRun = [&] {
          if (run.empty()) {
            return;
          }
          const int middle = std::ranges::min_element(run, {}, &Candidate::residual)->shift;
          for (const Candidate& c : run) {
            if (c.shift == middle || std::abs(c.shift - middle) > 1) {
              candidates.push_back(c);
              ++places;
            }
          }
          run.clear();
        };
        for (std::size_t i = 0; i < offsets && places <= kMaxCandidates; ++i) {
          running += eligible[i];
          const int offset = first + static_cast<int>(i);
          if (!enough(votes[i], running)) {
            endRun();
            continue;
          }
          if (mode == Mode::Exact) {
            candidates.push_back({.shift = offset - m_lastTop, .missShare = (running - votes[i]) * 1000 / running});
            ++places;
            continue;
          }
          // The sum of a row says little; the blocks have to allow it too.
          int allowed = 0;
          int seen = 0;
          std::uint64_t residual = 0;
          for (const int y : probes) {
            const int r = offset + y;
            if (r < 0 || r >= body - 1) {
              continue;
            }
            ++seen;
            if (const auto distance = blocksAllow(y, r)) {
              ++allowed;
              residual += *distance;
            } else if ((seen - allowed) * 4 > running) {
              break;
            }
          }
          if (!enough(allowed, running)) {
            endRun();
            continue;
          }
          run.push_back(
              {.shift = offset - m_lastTop,
               .missShare = (running - allowed) * 1000 / running,
               .residual = residual / static_cast<std::uint64_t>(allowed)}
          );
          // A run this long has its proofs counted when it ends; it must not grow without bound.
          if (run.size() > static_cast<std::size_t>(kMaxCandidates) + 2U) {
            return std::nullopt;
          }
        }
        endRun();
        if (places > kMaxCandidates) {
          return std::nullopt;
        }
        return candidates;
      }

      // Whether view row `now` cannot be the content of last row `before`.
      [[nodiscard]] bool differsAcross(Mode mode, int now, int before) {
        const int at = m_lastTop + before;
        if (!onPage(at)) {
          return false;
        }
        const std::uint8_t* next = onPage(at + 1) ? m_body[at + 1] : m_body[at];
        return compare(mode, m_view[now], m_body[at], next, m_view[std::min(now + 1, m_rows - 1)]) > m_narrow;
      }

      // A row at an end of the view that did not change is fixed when the content that would have to pass through it
      // differs: the partner row is |shift| further into the view.
      void findFixedRows(Mode mode, Fit& fit) {
        const int step = std::abs(fit.shift);
        if (step == 0) {
          return;
        }
        // From the inner end outwards: the first fixed row found decides.
        for (int y = std::min(m_staticTop, m_staticBottom - step) - 1; y >= 0; --y) {
          if (fit.shift > 0 ? differsAcross(mode, y, y + step) : differsAcross(mode, y + step, y)) {
            fit.fixedTop = y + 1;
            break;
          }
        }
        for (int y = std::max(m_staticBottom, m_staticTop + step); y < m_rows; ++y) {
          if (fit.shift > 0 ? differsAcross(mode, y - step, y) : differsAcross(mode, y, y - step)) {
            fit.fixedBottom = m_rows - y;
            break;
          }
        }
      }

      // The overlap rows that say most about which row a tolerant shift means: those whose body row differs most from
      // its two neighbours, going by the blocks.
      [[nodiscard]] std::vector<std::uint8_t> tellingRows(const Fit& fit) const {
        const int offset = m_lastTop + fit.shift;
        std::vector<std::pair<std::uint32_t, int>> rows; // how much a row says, and the row
        for (int y = std::max(fit.from, 1 - offset); y < fit.to && offset + y + 1 < static_cast<int>(m_body.size());
             ++y) {
          const int r = offset + y;
          const RowSignature& above = *m_bodySignatures[r - 1];
          const RowSignature& here = *m_bodySignatures[r];
          const RowSignature& under = *m_bodySignatures[r + 1];
          // Three equal rows cannot speak for one of them.
          if (above.hash == here.hash && here.hash == under.hash) {
            continue;
          }
          std::uint32_t says = 1; // rows that differ within a block's sum still count
          for (const int b : m_whole) {
            const auto i = static_cast<std::size_t>(b);
            const auto own = static_cast<int>(here.sums[i]);
            says += static_cast<std::uint32_t>(
                std::abs(own - static_cast<int>(above.sums[i])) + std::abs(own - static_cast<int>(under.sums[i]))
            );
          }
          rows.emplace_back(says, y);
        }
        if (rows.size() > kPickRows) {
          std::ranges::nth_element(rows, rows.begin() + kPickRows, std::ranges::greater{});
          rows.resize(kPickRows);
        }
        std::vector<std::uint8_t> telling(static_cast<std::size_t>(m_rows), 0);
        for (const auto& [says, y] : rows) {
          telling[static_cast<std::size_t>(y)] = 1;
        }
        return telling;
      }

      // Empty when the shift misses more than `bound`, without the worst columns.
      [[nodiscard]] std::optional<Misses> findMisses(Mode mode, const Fit& fit, std::int64_t bound) {
        const int offset = m_lastTop + fit.shift;
        const int extra = mode == Mode::Resampled ? 1 : 0;
        const auto missedIn = [&](int y) {
          return compare(
              mode, m_view[y], m_body[offset + y], m_body[offset + y + extra], m_view[std::min(y + 1, m_rows - 1)]
          );
        };
        Misses misses;
        misses.columns.assign(static_cast<std::size_t>(m_width), 0);
        std::vector<int> missedRows;
        std::vector<int> ignored;
        std::int64_t total = 0;
        // The worst columns, as narrow as a scrollbar in all, do not count. Returns their sum over the rows so far.
        const auto worstColumns = [&] {
          ignored.resize(static_cast<std::size_t>(m_width));
          std::iota(ignored.begin(), ignored.end(), 0);
          std::ranges::nth_element(ignored, ignored.begin() + m_narrow, std::ranges::greater{}, [&](int x) {
            return misses.columns[static_cast<std::size_t>(x)];
          });
          ignored.resize(static_cast<std::size_t>(m_narrow));
          std::int64_t sum = 0;
          for (const int x : ignored) {
            sum += misses.columns[static_cast<std::size_t>(x)];
          }
          return sum;
        };
        // Misses outside the worst columns only grow with more rows, so the shift is given up as soon as they pass.
        std::int64_t nextCheck = bound;
        const std::vector<std::uint8_t> telling =
            mode == Mode::Resampled ? tellingRows(fit) : std::vector<std::uint8_t>();
        for (int y = fit.from; y < fit.to; ++y) {
          // The sums that pick the row are taken while the rows are at hand.
          const int r = offset + y;
          if (!telling.empty() && telling[static_cast<std::size_t>(y)] != 0) {
            addDifferences(
                m_view[y], {m_body[r - 1], m_body[r], m_body[r + 1]}, m_mask.data(), m_width, misses.rowSums
            );
          }
          const int count = missedIn(y);
          if (count == 0) {
            continue;
          }
          total += count;
          missedRows.push_back(y);
          for (int x = 0; x < m_width; ++x) {
            misses.columns[static_cast<std::size_t>(x)] += m_marks[static_cast<std::size_t>(x)];
          }
          if (total > nextCheck) {
            const std::int64_t outside = total - worstColumns();
            if (outside > bound) {
              return std::nullopt;
            }
            nextCheck = total + std::max<std::int64_t>(bound - outside, 4LL * m_width);
          }
        }
        if (missedRows.empty()) {
          return misses;
        }
        if (total - worstColumns() > bound) {
          return std::nullopt;
        }
        for (const int x : ignored) {
          if (misses.columns[static_cast<std::size_t>(x)] != 0) {
            misses.dropped.push_back(x);
          }
          misses.columns[static_cast<std::size_t>(x)] = 0;
        }
        Places hidden;
        for (const int y : missedRows) {
          int count = missedIn(y);
          bool inside = false;
          for (const int x : ignored) {
            count -= m_marks[static_cast<std::size_t>(x)];
            inside = inside || (x >= m_side && x < m_width - m_side && m_marks[static_cast<std::size_t>(x)] != 0);
          }
          if (inside) {
            hidden.add(y);
            misses.places = hidden.count;
          }
          if (count == 0) {
            continue;
          }
          misses.badRows.push_back(y);
          misses.span = y - misses.badRows.front() + 1;
          misses.pixels += count;
          misses.contentRows += m_content[static_cast<std::size_t>(y)];
        }
        return misses;
      }

      // Sets the rows that stay at the view's ends at the fit's shift, and the rows between that the body has too.
      void frameRows(Mode mode, Fit& fit) {
        fit.fixedTop = 0;
        fit.fixedBottom = 0;
        findFixedRows(mode, fit);
        const int offset = m_lastTop + fit.shift;
        const int extra = mode == Mode::Resampled ? 1 : 0;
        // Fixed rows are no content, neither in the picture nor at the ends of the body.
        fit.from = std::max(fit.fixedTop, fit.fixedTop - offset);
        fit.to = std::min(m_rows - fit.fixedBottom, static_cast<int>(m_body.size()) - fit.fixedBottom - extra - offset);
      }

      // Empty when the shift has no evidence for or against it.
      [[nodiscard]] std::optional<Fit> evaluate(Mode mode, int shift, std::int64_t bound) {
        Fit fit{.shift = shift};
        frameRows(mode, fit);
        const int rows = fit.to - fit.from;
        if (rows < m_minOverlap) {
          return std::nullopt;
        }
        auto misses = findMisses(mode, fit, bound);
        if (!misses) {
          return std::nullopt;
        }
        fit.missed = misses->pixels;
        fit.dropped = std::move(misses->dropped);
        fit.places = misses->places;
        // A shift that has something to forgive needs half of the view; it can still speak against others. A narrow
        // column left out with misses away from the sides is forgiven too, as it may be what tells lines apart.
        const bool forgiving = mode == Mode::Resampled || fit.missed > 0 || fit.places > 0;
        const bool bounded = (!forgiving || rows * 2 >= m_viewRows)
            && static_cast<std::int64_t>(fit.missed) * kPatchPart <= static_cast<std::int64_t>(rows) * m_width;

        const auto from = static_cast<std::size_t>(fit.from);
        const auto to = static_cast<std::size_t>(fit.to);
        if (mode == Mode::Exact) {
          const int agreeing = m_contentRows[to] - m_contentRows[from] - misses->contentRows;
          if (agreeing < kProofRows) {
            return std::nullopt;
          }
          // What changes in place is a patch: no taller than half the overlap and outweighed by what agrees.
          fit.proven = bounded && misses->span * 2 <= rows && agreeing >= static_cast<int>(misses->badRows.size());
          fit.forgiven = std::move(misses->badRows);
          return fit;
        }

        // A smooth slope fits many shifts within the tolerance, so only edges are evidence here.
        std::array<std::int64_t, kColumnGroups> missed{};
        for (int x = 0; x < m_width; ++x) {
          missed[static_cast<std::size_t>(x * kColumnGroups / m_width)] += misses->columns[static_cast<std::size_t>(x)];
        }
        std::array<std::int64_t, kColumnGroups> inGroups{};
        std::int64_t edges = 0;
        int edgedRows = 0;
        // Rendering noise is thin everywhere; a part that moves on its own is dense somewhere.
        const auto thin = [&] {
          return std::ranges::equal(missed, inGroups, [](std::int64_t miss, std::int64_t edge) {
            return miss * 2 <= edge + kProofRows;
          });
        };
        const auto outweighed = [&] { return static_cast<std::int64_t>(fit.missed) * kEdgesPerMiss <= edges; };
        // More rows only add edges, so the count stops once it is enough.
        for (int y = fit.from; y < fit.to && !(edgedRows >= kProofRows && outweighed() && thin()); ++y) {
          const Edges& row = edgesOf(y);
          edgedRows += row.all > 0 ? 1 : 0;
          edges += row.all;
          for (std::size_t g = 0; g < inGroups.size(); ++g) {
            inGroups[g] += row.groups[g];
          }
        }
        if (edgedRows < kProofRows) {
          return std::nullopt;
        }
        fit.rowSums = misses->rowSums;
        fit.proven = bounded && outweighed() && thin();
        fit.forgiven = std::move(misses->badRows);
        return fit;
      }

      // Whether two rows must differ in at least `pixels` pixels, as their block sums are too far apart. A differing
      // pixel moves a sum by 1020 at most, and one within the tolerance by 4 * tolerance.
      [[nodiscard]] bool
      differInAtLeast(Mode mode, const RowSignature& a, const RowSignature& b, int pixels) const noexcept {
        const int within = mode == Mode::Exact ? 0 : 4 * kResampleTolerance;
        const int enough = (pixels - 1) * (1020 - within);
        int apart = 0;
        for (const int block : m_whole) {
          const auto i = static_cast<std::size_t>(block);
          const int of =
              std::abs(static_cast<int>(a.sums[i]) - static_cast<int>(b.sums[i])) - within * blockPixels(block);
          apart += std::max(of, 0);
          if (apart > enough) {
            return true;
          }
        }
        return false;
      }

      // True when rows [from, to) of `pixels` show up again up to `maxPeriod` rows away, reading no further than
      // `reach` rows beyond them. Rows marked in `skip` say neither yes nor no. They show up where fewer than `bound`
      // pixels differ; a window of fewer than `whole` rows may differ in as much less.
      [[nodiscard]] bool repeatsIn(
          Mode mode, Rows pixels, Signatures signatures, int from, int to, int maxPeriod, int reach, std::int64_t bound,
          int whole, std::span<const std::uint8_t> skip = {}
      ) {
        const int lo = std::max(0, from - reach);
        const int hi = std::min(static_cast<int>(pixels.size()), to + reach);
        // Pixels of a row unlike the row above, counted when first asked for.
        std::vector<int> change(static_cast<std::size_t>(hi - lo), -1);
        const auto changeAt = [&](int y) {
          int& known = change[static_cast<std::size_t>(y - lo)];
          if (known < 0) {
            known = y > lo && signatures[y]->hash != signatures[y - 1]->hash
                ? compare(Mode::Exact, pixels[y], pixels[y - 1], pixels[y - 1])
                : 0;
          }
          return known;
        };
        // Grows a window from `start` in direction `step` until it covers `count` rows and enough content to say
        // something, and compares it with the rows `offset` away.
        const auto skipped = [&](int y, int offset) {
          return !skip.empty()
              && (skip[static_cast<std::size_t>(y)] != 0 || skip[static_cast<std::size_t>(y + offset)] != 0);
        };
        // The row whose change from the row above falls on step `n` into a window. Its first row is a change from a
        // row outside it, so steps count from 1.
        const auto edge = [](int y, int step) { return step > 0 ? y : y + 1; };
        const auto window = [&](int start, int step, int count, int offset) {
          const auto limit = static_cast<int>(std::max<std::int64_t>(1, bound * std::min(count, whole) / whole));
          // Rows that the window covers anyway, looked at first: one that differs for certain ends it at once.
          for (const int k : {count / 2, count / 4, count * 3 / 4, count - 1}) {
            const int y = start + k * step;
            if (y >= lo
                && y < hi
                && y + offset >= lo
                && y + offset < hi
                && !skipped(y, offset)
                && differInAtLeast(mode, *signatures[y], *signatures[y + offset], limit)) {
              return false;
            }
          }
          int missed = 0;
          int content = 0;
          int n = 0;
          for (int y = start; n < count || content < kRepeatRows; ++n, y += step) {
            if (y < lo || y >= hi || y + offset < lo || y + offset >= hi) {
              return false;
            }
            if (skipped(y, offset)) {
              continue;
            }
            if (signatures[y]->hash != signatures[y + offset]->hash) {
              if (differInAtLeast(mode, *signatures[y], *signatures[y + offset], limit - missed)) {
                return false;
              }
              missed += compare(mode, pixels[y], pixels[y + offset], pixels[y + offset]);
              if (missed >= limit) {
                return false;
              }
            }
            if (n > 0) {
              const int r = edge(y, step);
              const bool changed =
                  m_hashesTell ? r > lo && signatures[r]->hash != signatures[r - 1]->hash : changeAt(r) > 0;
              content += changed ? 1 : 0;
            }
          }
          // Faint short lines differ by few pixels, so what differs must also be little next to what the window holds.
          // A tolerant shift rests on less, so for it the margin alone decides.
          if (mode == Mode::Resampled || missed == 0) {
            return true;
          }
          std::int64_t changes = 0;
          for (int i = 1; i < n; ++i) {
            const int y = start + i * step;
            changes += skipped(y, offset) ? 0 : changeAt(edge(y, step));
          }
          return static_cast<std::int64_t>(missed) * kPatchPart <= changes;
        };
        for (int period = 1; period <= maxPeriod; ++period) {
          const int count = std::max(to - from - period, kProofRows);
          if (window(from, 1, count, period) || window(to - 1, -1, count, -period)) {
            return true;
          }
        }
        return false;
      }

      // True when the matched rows could as well lie a period away, possibly on an overlap too short to be found. A
      // long overlap shows its own period; a short one needs the picture and the body around it. Rows that the shift
      // forgave are no evidence, so they cannot tell the periods apart either.
      [[nodiscard]] bool repeats(Mode mode, const Fit& fit) {
        const int rows = fit.to - fit.from;
        const std::int64_t bound = rivalBound(fit.missed);
        if (rows * 2 >= m_rows) {
          std::vector<std::uint8_t> forgiven(static_cast<std::size_t>(m_rows), 0);
          for (const int y : fit.forgiven) {
            forgiven[static_cast<std::size_t>(y)] = 1;
          }
          // In a long overlap both positions are judged on what the fit is charged with: its dropped columns stay out.
          const std::vector<std::uint32_t> mask = m_mask;
          const std::vector<int> wholeBlocks = m_whole;
          const bool hashesTell = m_hashesTell;
          for (const int x : fit.dropped) {
            m_mask[static_cast<std::size_t>(x)] = 0;
            std::erase(m_whole, x / m_blockWidth);
            m_hashesTell = false;
          }
          const bool found =
              repeatsIn(mode, m_view, m_signatures, fit.from, fit.to, rows - kProofRows, 0, bound, rows, forgiven);
          m_mask = mask;
          m_whole = wholeBlocks;
          m_hashesTell = hashesTell;
          return found;
        }
        const int maxPeriod = rows + kMinOverlapCap;
        const int reach = maxPeriod + kMinOverlapCap;
        const int offset = m_lastTop + fit.shift;
        return repeatsIn(mode, m_view, m_signatures, fit.from, fit.to, maxPeriod, reach, bound, 1)
            || repeatsIn(
                   mode, m_body, m_bodySignatures, offset + fit.from, offset + fit.to, maxPeriod, reach, bound, 1
            );
      }

      // A tolerant shift is only good to a row: the pixel differences pick among it and its neighbours. False when two
      // of them match every pixel, so that nothing can pick.
      [[nodiscard]] static bool pickRow(Fit& fit) noexcept {
        const auto least = std::ranges::min_element(fit.rowSums);
        if (*least == 0 && std::ranges::count(fit.rowSums, std::uint64_t{0}) > 1) {
          return false;
        }
        fit.shift += static_cast<int>(least - fit.rowSums.begin()) - 1;
        return true;
      }

      Rows m_view;
      Signatures m_signatures;
      Rows m_body;
      Signatures m_bodySignatures;
      int m_lastTop; // body row that held view row 0 of the last placed picture; may lie outside the body
      int m_width;
      int m_rows;
      int m_viewRows; // m_rows and the rows under bars
      int m_narrow;
      int m_minOverlap;
      int m_margin; // pixels that an in-place change may account for
      int m_blockWidth;
      int m_blocks;
      std::size_t m_rowBytes;
      // View rows [m_staticTop, m_staticBottom) lie between the unchanged runs at both ends.
      int m_staticTop = 0;
      int m_staticBottom = 0;
      int m_changed = 0; // columns that differ from the last picture
      std::vector<std::uint32_t> m_all;
      std::vector<std::uint32_t> m_mask;
      std::vector<std::uint32_t> m_varies; // columns that differ from row to row, where some are unchanged
      std::vector<std::uint8_t> m_marks;
      int m_side; // columns at each side where a scrollbar may be
      std::vector<std::uint8_t> m_content;
      bool m_hashesTell = false; // a changed row hash means a change in the compared columns
      std::vector<int> m_used;   // signature blocks that shifts are sought on
      std::vector<int> m_whole;  // signature blocks whose columns are all compared
      // Sums over the view rows before each row.
      std::vector<int> m_contentRows;
      std::vector<std::optional<Edges>> m_edges; // per view row
    };

  } // namespace

  void PageStitcher::reset() { *this = PageStitcher(m_limits); }

  std::uint8_t* PageStitcher::bodyRow(int index) noexcept {
    const int at = m_frontGap + index;
    return m_blocks[static_cast<std::size_t>(at / kBlockRows)].pixels.data()
        + static_cast<std::size_t>(at % kBlockRows) * m_rowBytes;
  }

  const std::uint8_t* PageStitcher::bodyRow(int index) const noexcept {
    return const_cast<PageStitcher*>(this)->bodyRow(index);
  }

  RowSignature& PageStitcher::bodySignature(int index) noexcept {
    const int at = m_frontGap + index;
    return m_blocks[static_cast<std::size_t>(at / kBlockRows)].signatures[static_cast<std::size_t>(at % kBlockRows)];
  }

  std::span<const std::uint8_t> PageStitcher::row(int y) const noexcept {
    if (y < 0 || y >= height()) {
      return {};
    }
    if (y < m_headRows) {
      return {m_head.data() + static_cast<std::size_t>(y) * m_rowBytes, m_rowBytes};
    }
    if (y < m_headRows + m_bodyRows) {
      return {bodyRow(y - m_headRows), m_rowBytes};
    }
    return {m_foot.data() + static_cast<std::size_t>(y - m_headRows - m_bodyRows) * m_rowBytes, m_rowBytes};
  }

  ScreencopyImage PageStitcher::image() const {
    ScreencopyImage out{.width = m_width, .height = height(), .yInvert = false, .rgba = {}};
    out.rgba.reserve(static_cast<std::size_t>(out.height) * m_rowBytes);
    for (int y = 0; y < out.height; ++y) {
      const auto source = row(y);
      out.rgba.insert(out.rgba.end(), source.begin(), source.end());
    }
    return out;
  }

  bool PageStitcher::fitsLimits(int rows) const noexcept {
    return rows <= m_limits.maxRows && static_cast<std::int64_t>(m_width) * rows <= m_limits.maxPixels;
  }

  PageStitcher::Block PageStitcher::newBlock() const {
    return {
        .pixels = std::vector<std::uint8_t>(static_cast<std::size_t>(kBlockRows) * m_rowBytes),
        .signatures = std::vector<RowSignature>(static_cast<std::size_t>(kBlockRows)),
    };
  }

  void PageStitcher::growFront(int rows) {
    while (m_frontGap < rows) {
      m_blocks.push_front(newBlock());
      m_frontGap += kBlockRows;
    }
    m_frontGap -= rows;
    m_bodyRows += rows;
  }

  void PageStitcher::growBack(int rows) {
    m_bodyRows += rows;
    while (static_cast<int>(m_blocks.size()) * kBlockRows < m_frontGap + m_bodyRows) {
      m_blocks.push_back(newBlock());
    }
  }

  void PageStitcher::dropFront(int rows) {
    m_bodyRows -= rows;
    m_frontGap += rows;
    while (m_frontGap >= kBlockRows) {
      m_blocks.pop_front();
      m_frontGap -= kBlockRows;
    }
  }

  void PageStitcher::dropBack(int rows) { m_bodyRows -= rows; }

  // A bar that shows up over the area after the first picture stays in place between two pictures while the rest
  // moves, and is not what the page holds there.
  void PageStitcher::findBars(const Picture& picture) {
    const int viewRows = m_height - m_headRows - m_footRows;
    const std::vector<std::uint32_t> all(static_cast<std::size_t>(m_width), ~0U);
    for (const bool top : {true, false}) {
      int& bar = top ? m_barTop : m_barBottom;
      const auto viewRow = [&](int i) { return top ? i : viewRows - 1 - i; };
      const auto frameRow = [&](int i) { return static_cast<std::size_t>(m_headRows + viewRow(i)); };
      const auto hash = [&](int i) { return picture.signatures[frameRow(i)].hash; };
      int run = 0;
      while (run < viewRows / 2) {
        const std::size_t y = frameRow(run);
        // A known bar may have a cursor in it; a new one is exactly as before.
        if (hash(run) != m_previous[y].hash
            && (run >= bar || !staysButForOneBlock(picture.signatures[y], m_previous[y]))) {
          break;
        }
        ++run;
      }
      (top ? m_stayTop : m_stayBottom) = run;
      if (run == viewRows / 2) {
        continue; // at rest: what is known stays
      }
      int found = 0;
      for (int i = 0; i < run; ++i) {
        const int at = m_lastTop + viewRow(i);
        const bool differs = at >= 0 && at < m_bodyRows
            ? countOutside(picture.rows[frameRow(i)], bodyRow(at), bodyRow(at), all.data(), m_width, 0, nullptr)
                > m_width / 20
            : i < bar;
        if (differs) {
          found = i + 1;
        }
      }
      // Rows that repeat further into the view may stay in place by chance; a new bar holds something of its own.
      int own = 0;
      for (int i = 0; i + 1 < found && own < kBarRows; ++i) {
        bool alone = hash(i) != hash(i + 1);
        for (int j = found; alone && j < viewRows; ++j) {
          alone = hash(j) != hash(i);
        }
        own += alone ? 1 : 0;
      }
      bar = found <= bar || own >= kBarRows ? found : 0;
    }
  }

  Outcome PageStitcher::place(const Picture& picture, const Placement& placement) {
    const int viewTop = m_headRows + placement.skipTop;
    // Rows that stay in place become the head or the foot when the last picture reached that end of the body, which
    // therefore holds them. Otherwise they are only left out, as after a loss, when nothing says that they stayed.
    const bool atStart = !m_lost && m_barTop == 0 && m_lastTop == 0;
    const bool atEnd = !m_lost && m_barBottom == 0 && m_lastTop + (m_height - m_headRows - m_footRows) == m_bodyRows;
    const int headMoved = atStart ? placement.fixedTop : 0;
    const int footMoved = atEnd ? placement.fixedBottom : 0;
    const int rows = placement.rows - placement.fixedTop - placement.fixedBottom;
    const int firstRow = viewTop + placement.fixedTop;
    // The body row, before growing, that takes the first row.
    const int top = placement.offset + placement.fixedTop - headMoved;
    const int bodyRows = m_bodyRows - placement.dropStart - placement.dropEnd - headMoved - footMoved;
    const int before = std::max(0, -top);
    const int after = std::max(0, top + rows - bodyRows);
    if (before + after > 0
        && !fitsLimits(m_headRows + m_footRows + headMoved + footMoved + bodyRows + before + after)) {
      return Full{};
    }

    // Rows that stay in place at the view's ends keep the pixels that this picture shows. Those next to the page's
    // rows are taken before the body moves.
    const auto copyRows = [&](std::vector<std::uint8_t>& to, std::size_t at, int from, int count) {
      for (int y = 0; y < count; ++y) {
        const std::uint8_t* source = picture.rows[static_cast<std::size_t>(from + y)];
        to.insert(
            to.begin() + static_cast<std::ptrdiff_t>(at + static_cast<std::size_t>(y) * m_rowBytes), source,
            source + m_rowBytes
        );
      }
    };
    dropFront(placement.dropStart);
    dropBack(placement.dropEnd);
    dropFront(headMoved);
    dropBack(footMoved);
    copyRows(m_head, m_head.size(), m_headRows, headMoved);
    copyRows(m_foot, 0, m_height - m_footRows - footMoved, footMoved);
    m_headRows += headMoved;
    m_footRows += footMoved;

    // A run of rows unlike the page's at an edge of the view may lie under something that just showed up there, so
    // the page keeps the rows it has there. Plain rows, rows new to the page and rows in doubt do not end the run.
    const auto onPage = [&](int y) { return top + y >= 0 && top + y < bodyRows; };
    m_doubtStart = std::min(m_stayTop, m_addedStart + m_doubtStart);
    m_doubtEnd = std::min(m_stayBottom, m_addedEnd + m_doubtEnd);
    const auto doubted = [&](int y) { return top + y < m_doubtStart || top + y >= bodyRows - m_doubtEnd; };
    const auto source = [&](int y) { return static_cast<std::size_t>(firstRow + y); };
    const auto held = [&](int edge, int step) {
      int count = 0;
      for (int i = 0, y = edge; i + 1 < rows; ++i, y += step) {
        if (!onPage(y) || doubted(y)) {
          continue;
        }
        const std::uint64_t hash = picture.signatures[source(y)].hash;
        const bool differs = placement.resampled ? std::ranges::binary_search(placement.forgiven, y)
                                                 : hash != bodySignature(top + y).hash;
        if (differs) {
          count = i + 1;
        } else if (hash != picture.signatures[source(y + step)].hash) {
          break;
        }
      }
      // A plain strip is kept off as a whole: a tolerant match explains its rows next to the page's blank ones.
      while (count > 0
             && count < rows
             && picture.signatures[source(edge + count * step)].hash
                 == picture.signatures[source(edge + (count - 1) * step)].hash) {
        ++count;
      }
      return count;
    };
    const int keptTop = held(0, 1);
    const int keptBottom = held(rows - 1, -1);

    growFront(before);
    growBack(after);
    for (int y = 0; y < rows; ++y) {
      // Rows that the page already has as they are stay as they are.
      const bool same = onPage(y) && bodySignature(top + before + y).hash == picture.signatures[source(y)].hash;
      if (!onPage(y) || (!same && y >= keptTop && y < rows - keptBottom)) {
        std::memcpy(bodyRow(top + before + y), picture.rows[source(y)], m_rowBytes);
        bodySignature(top + before + y) = picture.signatures[source(y)];
      }
    }
    m_lastTop = top + before - (firstRow - m_headRows);
    m_addedStart = before;
    m_addedEnd = after;
    // Grown rows are counted net of those dropped from under a bar.
    if (before > placement.dropStart) {
      return Grew{.rows = before - placement.dropStart, .at = Edge::Start};
    }
    if (after > placement.dropEnd) {
      return Grew{.rows = after - placement.dropEnd, .at = Edge::End};
    }
    return Seen{.offset = m_lastTop};
  }

  Outcome PageStitcher::stitch(const Picture& picture) {
    const int viewRows = m_height - m_headRows - m_footRows;
    if (viewRows < 2) {
      return Lost{};
    }
    const int barTop = m_barTop;
    const int barBottom = m_barBottom;
    findBars(picture);
    const Outcome outcome = match(picture);
    m_lost = std::holds_alternative<Lost>(outcome);
    // A view that found no place teaches no bar.
    if (m_lost) {
      m_barTop = barTop;
      m_barBottom = barBottom;
    }
    return outcome;
  }

  bool PageStitcher::movedWithPage(const Picture& picture, int from, int count, int shift) noexcept {
    const auto hash = [&](int y) { return picture.signatures[static_cast<std::size_t>(m_headRows + y)].hash; };
    int telling = 0;
    for (int y = from; y < from + count; ++y) {
      // Rows that the last picture added from there may be the bar's own.
      const int at = m_lastTop + shift + y;
      if (at < std::min(m_addedStart, m_barTop) || at >= m_bodyRows - std::min(m_addedEnd, m_barBottom)) {
        continue;
      }
      if (hash(y) != bodySignature(at).hash) {
        return false;
      }
      telling += y > from && hash(y) != hash(y - 1) ? 1 : 0;
    }
    return telling >= kBarRows;
  }

  Outcome PageStitcher::match(const Picture& picture) {
    const int viewRows = m_height - m_headRows - m_footRows;
    // Rows that the last picture added from under a bar are not the page's.
    Placement placement;
    placement.dropStart = std::min(m_addedStart, m_barTop);
    placement.dropEnd = std::min(m_addedEnd, m_barBottom);
    placement.skipTop = m_barTop;
    placement.rows = viewRows - m_barTop - m_barBottom;
    const int bodyRows = m_bodyRows - placement.dropStart - placement.dropEnd;
    if (placement.rows < 2 || bodyRows < 1) {
      return Lost{};
    }
    std::vector<const std::uint8_t*> body(static_cast<std::size_t>(bodyRows));
    std::vector<const RowSignature*> bodySignatures(static_cast<std::size_t>(bodyRows));
    for (int y = 0; y < bodyRows; ++y) {
      body[static_cast<std::size_t>(y)] = bodyRow(placement.dropStart + y);
      bodySignatures[static_cast<std::size_t>(y)] = &bodySignature(placement.dropStart + y);
    }
    std::vector<const RowSignature*> signatures(static_cast<std::size_t>(placement.rows));
    const auto viewTop = static_cast<std::size_t>(m_headRows + m_barTop);
    for (std::size_t y = 0; y < signatures.size(); ++y) {
      signatures[y] = &picture.signatures[viewTop + y];
    }
    const Reference reference{
        .body = body,
        .bodySignatures = bodySignatures,
        .lastTop = m_lastTop - placement.dropStart + m_barTop,
        .viewRows = viewRows,
    };
    Matcher matcher(Rows(picture.rows).subspan(viewTop, signatures.size()), signatures, reference, m_width);
    // Changed only when the view differs from the picture before, not merely from the page.
    const auto changed = [&] {
      const auto from = static_cast<std::ptrdiff_t>(m_headRows + m_barTop);
      const auto to = static_cast<std::ptrdiff_t>(m_headRows + viewRows - m_barBottom);
      return !std::ranges::equal(
          picture.signatures.begin() + from, picture.signatures.begin() + to, m_previous.begin() + from,
          m_previous.begin() + to, {}, &RowSignature::hash, &RowSignature::hash
      );
    };
    if (matcher.nothingMoved()) {
      return Same{.changed = matcher.changeRecurs() && changed()};
    }
    matcher.markVaryingColumns();
    for (const Mode mode : {Mode::Exact, Mode::Resampled}) {
      Fit fit;
      const Verdict verdict = matcher.search(mode, fit);
      if (verdict == Verdict::Ambiguous) {
        break;
      }
      if (verdict == Verdict::Found) {
        if (fit.shift == 0) {
          return Same{.changed = changed()};
        }
        // A bar stays while the page moves under it. Rows taken for one that show what the page holds where the move
        // brought them scrolled along, so there is no bar: the picture is matched again without it.
        const bool noTop = m_barTop > 0 && movedWithPage(picture, 0, m_barTop, fit.shift);
        const bool noBottom = m_barBottom > 0 && movedWithPage(picture, viewRows - m_barBottom, m_barBottom, fit.shift);
        if (noTop || noBottom) {
          m_barTop = noTop ? 0 : m_barTop;
          m_barBottom = noBottom ? 0 : m_barBottom;
          return match(picture);
        }
        if (matcher.fixedColumnsTooWide(mode, fit)) {
          break;
        }
        placement.offset = reference.lastTop + fit.shift;
        placement.fixedTop = fit.fixedTop;
        placement.fixedBottom = fit.fixedBottom;
        placement.resampled = mode == Mode::Resampled;
        // The kept rows are counted from the first row that is written.
        for (const int y : fit.forgiven) {
          placement.forgiven.push_back(y - fit.fixedTop);
        }
        return place(picture, placement);
      }
    }
    return Lost{};
  }

  Outcome PageStitcher::add(const ScreencopyImage& frame) {
    if (frame.width <= 0
        || frame.height <= 0
        || frame.rgba.size() != static_cast<std::size_t>(frame.width) * static_cast<std::size_t>(frame.height) * 4U) {
      return Lost{};
    }
    if (!empty() && (frame.width != m_width || frame.height != m_height)) {
      return Lost{};
    }
    if (empty()
        && (frame.height > m_limits.maxRows
            || static_cast<std::int64_t>(frame.width) * frame.height > m_limits.maxPixels)) {
      return Full{};
    }

    const std::size_t rowBytes = static_cast<std::size_t>(frame.width) * 4U;
    Picture picture;
    picture.rows.resize(static_cast<std::size_t>(frame.height));
    picture.signatures.resize(static_cast<std::size_t>(frame.height));
    for (int y = 0; y < frame.height; ++y) {
      const int stored = frame.yInvert ? frame.height - 1 - y : y;
      const std::uint8_t* row = frame.rgba.data() + static_cast<std::size_t>(stored) * rowBytes;
      picture.rows[static_cast<std::size_t>(y)] = row;
      picture.signatures[static_cast<std::size_t>(y)] = signRow(row, frame.width);
    }

    Outcome outcome = Started{};
    if (empty()) {
      m_width = frame.width;
      m_height = frame.height;
      m_rowBytes = rowBytes;
      growBack(m_height);
      for (int y = 0; y < m_height; ++y) {
        std::memcpy(bodyRow(y), picture.rows[static_cast<std::size_t>(y)], m_rowBytes);
        bodySignature(y) = picture.signatures[static_cast<std::size_t>(y)];
      }
    } else {
      outcome = stitch(picture);
      // What a picture added can only turn out to lie under a bar with the next one that shows something else.
      if (!std::holds_alternative<Grew>(outcome)
          && !std::holds_alternative<Seen>(outcome)
          && !std::holds_alternative<Same>(outcome)) {
        m_addedStart = 0;
        m_addedEnd = 0;
        m_doubtStart = 0;
        m_doubtEnd = 0;
      }
    }
    m_previous = std::move(picture.signatures);
    return outcome;
  }

} // namespace page_stitcher
