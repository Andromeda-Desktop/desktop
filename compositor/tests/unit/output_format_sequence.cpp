#include "check.h"
#include "output/format_sequence.h"
#include "settings/value_parse.h"

#include <algorithm>
#include <drm_fourcc.h>
#include <vector>

// Pulls the C++ math headers in before `static` is defined away below.
#include <cmath> // IWYU pragma: keep

extern "C" {
// wlroots uses C99 array parameter syntax in headers included by wlr_output.h.
#define static
#include <wlr/types/wlr_output.h>
#undef static
}

using andromeda::FormatCommitResult;
using andromeda::FormatSequenceOps;
using andromeda::FormatSequenceParams;
using andromeda::FormatSequenceResult;
using andromeda::FormatTier;
using andromeda::ModesetPolicy;
using andromeda::RefreshPass;
using andromeda::StageResult;
using andromeda::runFormatSequence;

namespace {

  // Minimal params. SDR8 only, no HDR, no mode override.
  FormatSequenceParams sdr8Params() {
    return FormatSequenceParams{
        .hdrRequested = false,
        .imageDescAvailable = false,
        .hdrWasActive = false,
        .currentRenderFormat = DRM_FORMAT_XRGB8888,
        .bitDepth = 8,
        .tryVrrOn = false,
        .configuredModeSpec = nullptr,
        .automaticMode = {},
        .preferredMode = nullptr,
        .keptLiveMode = nullptr,
        .refreshOnlyChange = false,
        .modeFallbackAlreadyWarned = false,
        .vrrDroppedTier = std::nullopt,
        .earlyHdrFail = {},
    };
  }

  // Scripted backend. Test and commit results are consumed in call order, and the
  // last entry repeats once the list is exhausted.
  struct MockOps {
    enum class Kind : uint8_t { StageSdr, StageHdr, Test, Commit };

    struct Call {
      Kind kind;
      uint32_t format;
      bool vrr;
    };

    std::vector<Call> calls;
    std::vector<bool> testResults;
    std::vector<bool> commitResults;
    std::vector<size_t> retryCommitIndices;
    std::vector<uint32_t> nonPrimaryFormats;
    size_t testIndex = 0;
    size_t commitIndex = 0;
    uint32_t stagedFormat = 0;
    bool stagedVrr = false;
    bool imageDescCleared = false;
    bool modeFallbackWarned = false;
    std::vector<FormatTier> vrrWarnings;
    wlr_output_mode* stagedMode = nullptr;
    bool modesetAllowed = true;
    uint32_t liveFormat = DRM_FORMAT_XRGB8888; // the lit output's render format; another one needs a modeset
    bool liveHdr = false;
    std::vector<bool> testModeset;   // whether each test allowed a modeset
    std::vector<bool> commitModeset; // whether each commit allowed a modeset

    static bool next(const std::vector<bool>& script, size_t& index, bool fallback) {
      if (script.empty()) {
        return fallback;
      }
      const bool value = script[std::min(index, script.size() - 1)];
      ++index;
      return value;
    }

    bool stage(Kind kind, uint32_t fmt, bool vrr) {
      calls.push_back({kind, fmt, vrr});
      if (std::ranges::find(nonPrimaryFormats, fmt) != nonPrimaryFormats.end()) {
        return false;
      }
      stagedFormat = fmt;
      stagedVrr = vrr;
      return true;
    }

    // Mirrors Output: a staged mode allows a modeset, and so does a format or HDR change unless the policy forbids it.
    StageResult stageColor(Kind kind, uint32_t fmt, bool vrr, bool hdr, ModesetPolicy policy) {
      if (std::ranges::find(nonPrimaryFormats, fmt) != nonPrimaryFormats.end()) {
        calls.push_back({kind, fmt, vrr});
        return StageResult::Unsupported;
      }
      if (policy == ModesetPolicy::Forbidden && (fmt != liveFormat || hdr != liveHdr)) {
        return StageResult::NeedsModeset;
      }
      stage(kind, fmt, vrr);
      modesetAllowed = policy == ModesetPolicy::Allowed;
      return StageResult::Staged;
    }

    [[nodiscard]] size_t count(Kind kind) const {
      return static_cast<size_t>(std::ranges::count_if(calls, [&](const Call& c) { return c.kind == kind; }));
    }

    // The staged format and VRR state of every commit attempt, in order.
    [[nodiscard]] std::vector<Call> commits() const {
      std::vector<Call> out;
      for (const Call& c : calls) {
        if (c.kind == Kind::Commit) {
          out.push_back(c);
        }
      }
      return out;
    }

    FormatSequenceOps ops() {
      return FormatSequenceOps{
          .stageSdr = [this](uint32_t fmt, bool vrr,
                             ModesetPolicy policy) { return stageColor(Kind::StageSdr, fmt, vrr, false, policy); },
          .stageHdr = [this](uint32_t fmt, bool vrr,
                             ModesetPolicy policy) { return stageColor(Kind::StageHdr, fmt, vrr, true, policy); },
          .test =
              [this] {
                calls.push_back({Kind::Test, stagedFormat, stagedVrr});
                testModeset.push_back(modesetAllowed);
                return next(testResults, testIndex, false);
              },
          .commit =
              [this] {
                calls.push_back({Kind::Commit, stagedFormat, stagedVrr});
                commitModeset.push_back(modesetAllowed);
                const size_t index = commitIndex;
                const bool committed = next(commitResults, commitIndex, true);
                if (std::ranges::find(retryCommitIndices, index) != retryCommitIndices.end()) {
                  return FormatCommitResult::Retry;
                }
                return committed ? FormatCommitResult::Committed : FormatCommitResult::Rejected;
              },
          .clearImageDescription = [this] { imageDescCleared = true; },
          .stageMode = [this](wlr_output_mode* m) { stagedMode = m; },
          .warnModeFallback = [this](std::string_view, const wlr_output_mode&) { modeFallbackWarned = true; },
          .warnVrrDropped = [this](FormatTier tier) { vrrWarnings.push_back(tier); },
      };
    }
  };

  using Kind = MockOps::Kind;

} // namespace

// SDR8 baseline: XR24 must pass its test before it is committed.
ANDROMEDA_TEST(sdr8CommitsXr24) {
  MockOps m;
  m.testResults = {true};

  const FormatSequenceResult r = runFormatSequence(sdr8Params(), m.ops());

  CHECK(r.committed);
  CHECK(!r.usedModeFallback);
  CHECK(r.committedTier == FormatTier::Sdr8);
  CHECK_EQ(r.committedFormat, uint32_t{DRM_FORMAT_XRGB8888});
  CHECK_EQ(m.count(Kind::Test), size_t{1});
  CHECK_EQ(m.count(Kind::Commit), size_t{1});
}

ANDROMEDA_TEST(sdr8StageFailureSkipsTestAndCommit) {
  MockOps m;
  m.nonPrimaryFormats = {DRM_FORMAT_XRGB8888};
  m.testResults = {true};

  const FormatSequenceResult r = runFormatSequence(sdr8Params(), m.ops());

  CHECK(!r.committed);
  CHECK(!r.retry);
  CHECK_EQ(m.count(Kind::Test), size_t{0});
  CHECK_EQ(m.count(Kind::Commit), size_t{0});
}

// A rejected VRR swapchain must retry without VRR before rendering a frame.
ANDROMEDA_TEST(sdr8TestRejectionRetriesWithoutVrr) {
  MockOps m;
  m.testResults = {false, true};

  FormatSequenceParams p = sdr8Params();
  p.tryVrrOn = true;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(r.vrrDropped);
  CHECK(!r.usedModeFallback);
  CHECK_EQ(m.count(Kind::Test), size_t{2});
  const auto commits = m.commits();
  CHECK_EQ(commits.size(), size_t{1});
  if (commits.size() == 1) {
    CHECK(!commits[0].vrr);
  }
  CHECK_EQ(m.vrrWarnings.size(), size_t{1});
  if (m.vrrWarnings.size() == 1) {
    CHECK(m.vrrWarnings[0] == FormatTier::Sdr8);
  }
}

// SDR10: XR30 fails its test, XB30 passes and is the only commit.
ANDROMEDA_TEST(sdr10XR30TestFailedFallsBackToXB30) {
  MockOps m;
  m.testResults = {false, true};

  FormatSequenceParams p = sdr8Params();
  p.bitDepth = 10;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(r.sdr10Fail.empty());
  CHECK(r.committedTier == FormatTier::Sdr10);
  CHECK_EQ(r.committedFormat, uint32_t{DRM_FORMAT_XBGR2101010});
  CHECK_EQ(m.count(Kind::Test), size_t{2});
  CHECK_EQ(m.count(Kind::Commit), size_t{1});
}

// Keep XB30 when it is already active instead of switching to XR30.
ANDROMEDA_TEST(sdr10PrefersActiveXB30) {
  MockOps m;
  m.testResults = {true};

  FormatSequenceParams p = sdr8Params();
  p.bitDepth = 10;
  p.currentRenderFormat = DRM_FORMAT_XBGR2101010;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(r.committedTier == FormatTier::Sdr10);
  CHECK_EQ(r.committedFormat, uint32_t{DRM_FORMAT_XBGR2101010});
  CHECK_EQ(m.count(Kind::Test), size_t{1});
  const auto commits = m.commits();
  CHECK_EQ(commits.size(), size_t{1});
  CHECK_EQ(commits[0].format, uint32_t{DRM_FORMAT_XBGR2101010});
}

// SDR10: Both 10-bit formats fail their tests. Nothing is committed for them,
// the reason is set, and XR24 commits.
ANDROMEDA_TEST(sdr10BothRejectedSetsFallbackReasonAndCommitsSdr8) {
  MockOps m;
  m.testResults = {false, false, true};

  FormatSequenceParams p = sdr8Params();
  p.bitDepth = 10;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK_EQ(r.sdr10Fail, std::string_view{"backend rejected all 10-bit SDR render formats"});
  CHECK(r.committedTier == FormatTier::Sdr8);
  const auto commits = m.commits();
  CHECK_EQ(commits.size(), size_t{1});
  CHECK_EQ(commits[0].format, uint32_t{DRM_FORMAT_XRGB8888});
}

// A format outside the primary plane set is skipped without a test.
ANDROMEDA_TEST(nonPrimaryFormatIsNotTested) {
  MockOps m;
  m.nonPrimaryFormats = {DRM_FORMAT_XRGB2101010};
  m.testResults = {true};

  FormatSequenceParams p = sdr8Params();
  p.bitDepth = 10;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK_EQ(r.committedFormat, uint32_t{DRM_FORMAT_XBGR2101010});
  CHECK_EQ(m.count(Kind::Test), size_t{1});
}

// VRR retry: XR24 commit fails with VRR and succeeds without it.
ANDROMEDA_TEST(vrrRetryCommitsWithoutVrr) {
  MockOps m;
  m.testResults = {true};
  m.commitResults = {false, true};

  FormatSequenceParams p = sdr8Params();
  p.tryVrrOn = true;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(r.vrrDropped);
  const auto commits = m.commits();
  CHECK_EQ(commits.size(), size_t{2});
  CHECK(commits[0].vrr == true);
  CHECK(commits[1].vrr == false);
  CHECK_EQ(m.vrrWarnings.size(), size_t{1});
  CHECK(m.vrrWarnings[0] == FormatTier::Sdr8);
}

// SDR10 VRR retry: Both formats fail with VRR. The active XB30 passes
// without VRR and is the only commit.
ANDROMEDA_TEST(sdr10VrrRetryWarnsWhenVrrDropped) {
  MockOps m;
  m.testResults = {false, false, true};

  FormatSequenceParams p = sdr8Params();
  p.bitDepth = 10;
  p.currentRenderFormat = DRM_FORMAT_XBGR2101010;
  p.tryVrrOn = true;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(r.sdr10Fail.empty());
  CHECK(r.committedTier == FormatTier::Sdr10);
  CHECK_EQ(r.committedFormat, uint32_t{DRM_FORMAT_XBGR2101010});
  CHECK(r.vrrDropped);
  CHECK_EQ(m.count(Kind::Test), size_t{3});
  const auto commits = m.commits();
  CHECK_EQ(commits.size(), size_t{1});
  CHECK(commits[0].vrr == false);
  CHECK_EQ(commits[0].format, uint32_t{DRM_FORMAT_XBGR2101010});
  CHECK_EQ(m.vrrWarnings.size(), size_t{1});
  CHECK(m.vrrWarnings[0] == FormatTier::Sdr10);
}

// HDR VRR retry: HDR only passes its test without VRR.
ANDROMEDA_TEST(hdrVrrRetryWarnsWhenVrrDropped) {
  MockOps m;
  m.testResults = {false, false, true};

  FormatSequenceParams p = sdr8Params();
  p.hdrRequested = true;
  p.imageDescAvailable = true;
  p.tryVrrOn = true;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(r.committedTier == FormatTier::Hdr);
  CHECK_EQ(m.count(Kind::Commit), size_t{1});
  CHECK_EQ(m.vrrWarnings.size(), size_t{1});
  CHECK(m.vrrWarnings[0] == FormatTier::Hdr);
}

// No warning when VRR is kept.
ANDROMEDA_TEST(sdr10WithVrrDoesNotWarn) {
  MockOps m;
  m.testResults = {true};

  FormatSequenceParams p = sdr8Params();
  p.bitDepth = 10;
  p.tryVrrOn = true;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(!r.vrrDropped);
  CHECK(m.commits()[0].vrr == true);
  CHECK(m.vrrWarnings.empty());
}

// The VRR warning is not repeated when the same tier dropped VRR last time.
ANDROMEDA_TEST(vrrWarningNotRepeatedForSameTier) {
  MockOps m;
  m.testResults = {true};
  m.commitResults = {false, true};

  FormatSequenceParams p = sdr8Params();
  p.tryVrrOn = true;
  p.vrrDroppedTier = FormatTier::Sdr8;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(r.vrrDropped);
  CHECK(m.vrrWarnings.empty());
}

// The VRR warning comes back when a different tier drops VRR.
ANDROMEDA_TEST(vrrWarningRepeatsWhenTierChanges) {
  MockOps m;
  m.testResults = {true};
  m.commitResults = {false, true};

  FormatSequenceParams p = sdr8Params();
  p.tryVrrOn = true;
  p.vrrDroppedTier = FormatTier::Hdr;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK_EQ(m.vrrWarnings.size(), size_t{1});
  CHECK(m.vrrWarnings[0] == FormatTier::Sdr8);
}

// A failed XR30 commit ends the tier; XB30 is only considered when XR30
// fails its pre-commit test.
ANDROMEDA_TEST(sdr10CommitFailureFallsThroughToSdr8) {
  MockOps m;
  m.testResults = {true};
  m.commitResults = {false, true};

  FormatSequenceParams p = sdr8Params();
  p.bitDepth = 10;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK_EQ(r.sdr10Fail, std::string_view{"10-bit SDR commit rejected by backend"});
  CHECK(r.committedTier == FormatTier::Sdr8);
  const auto commits = m.commits();
  CHECK_EQ(commits.size(), size_t{2});
  CHECK_EQ(commits[0].format, uint32_t{DRM_FORMAT_XRGB2101010});
  CHECK_EQ(commits[1].format, uint32_t{DRM_FORMAT_XRGB8888});
  CHECK_EQ(m.count(Kind::Test), size_t{2});
}

// HDR commit failure drops to SDR10 without committing the other HDR format.
ANDROMEDA_TEST(hdrCommitFailureFallsThroughToSdr10) {
  MockOps m;
  m.testResults = {true};
  m.commitResults = {false, true};

  FormatSequenceParams p = sdr8Params();
  p.hdrRequested = true;
  p.imageDescAvailable = true;
  p.bitDepth = 10;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK_EQ(r.hdrFail, std::string_view{"HDR commit rejected by backend"});
  CHECK(r.sdr10Fail.empty());
  CHECK(r.committedTier == FormatTier::Sdr10);
  CHECK(m.imageDescCleared);
  CHECK_EQ(m.count(Kind::StageHdr), size_t{1});
  CHECK_EQ(m.count(Kind::Commit), size_t{2});
}

// A render/build failure is not evidence that HDR or its selected format is
// unsupported. Stop before capability fallbacks so the frame can retry.
ANDROMEDA_TEST(retryableHdrApplyFailureStopsBeforeSdrFallback) {
  MockOps m;
  m.testResults = {true};
  m.commitResults = {true};
  m.retryCommitIndices = {0};

  FormatSequenceParams p = sdr8Params();
  p.hdrRequested = true;
  p.imageDescAvailable = true;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(!r.committed);
  CHECK(r.retry);
  CHECK(!m.imageDescCleared);
  CHECK_EQ(m.count(Kind::Commit), size_t{1});
}

// A failed HDR+VRR commit retries the same format without VRR
// directly. It neither tests the retry nor considers the alternate format.
ANDROMEDA_TEST(hdrCommitFailureRetriesSameFormatWithoutVrr) {
  MockOps m;
  m.testResults = {true};
  m.commitResults = {false, true};

  FormatSequenceParams p = sdr8Params();
  p.hdrRequested = true;
  p.imageDescAvailable = true;
  p.tryVrrOn = true;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(r.committedTier == FormatTier::Hdr);
  CHECK_EQ(r.committedFormat, uint32_t{DRM_FORMAT_XRGB2101010});
  CHECK(r.hdrFail.empty());
  CHECK(r.vrrDropped);
  CHECK(!m.imageDescCleared);
  const auto commits = m.commits();
  CHECK_EQ(commits.size(), size_t{2});
  CHECK(commits[0].vrr);
  CHECK(!commits[1].vrr);
  CHECK_EQ(commits[1].format, commits[0].format);
  CHECK_EQ(m.count(Kind::Test), size_t{1});
  CHECK_EQ(m.count(Kind::StageHdr), size_t{2});
  CHECK_EQ(m.vrrWarnings.size(), size_t{1});
  CHECK(m.vrrWarnings[0] == FormatTier::Hdr);
}

// If both commits fail, HDR falls through without trying XB30.
ANDROMEDA_TEST(hdrBothCommitsFailFallsThroughToSdr8) {
  MockOps m;
  m.testResults = {true};
  m.commitResults = {false, false, true};

  FormatSequenceParams p = sdr8Params();
  p.hdrRequested = true;
  p.imageDescAvailable = true;
  p.tryVrrOn = true;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(r.committedTier == FormatTier::Sdr8);
  CHECK_EQ(r.hdrFail, std::string_view{"HDR commit rejected by backend"});
  CHECK(!r.vrrDropped);
  CHECK(m.imageDescCleared);
  CHECK(m.vrrWarnings.empty());
  const auto commits = m.commits();
  CHECK_EQ(commits.size(), size_t{3});
  CHECK(commits[0].vrr);
  CHECK(!commits[1].vrr);
  CHECK(commits[2].vrr);
  CHECK_EQ(commits[0].format, uint32_t{DRM_FORMAT_XRGB2101010});
  CHECK_EQ(commits[1].format, uint32_t{DRM_FORMAT_XRGB2101010});
  CHECK_EQ(commits[2].format, uint32_t{DRM_FORMAT_XRGB8888});
  CHECK_EQ(m.count(Kind::Test), size_t{2});
}

// A weak pre-commit test can accept VRR even though the real commit rejects it.
// Retry the same SDR10 format without testing it again.
ANDROMEDA_TEST(sdr10CommitFailureRetriesSameFormatWithoutVrr) {
  MockOps m;
  m.testResults = {true};
  m.commitResults = {false, true};

  FormatSequenceParams p = sdr8Params();
  p.bitDepth = 10;
  p.tryVrrOn = true;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(r.committedTier == FormatTier::Sdr10);
  CHECK_EQ(r.committedFormat, uint32_t{DRM_FORMAT_XRGB2101010});
  CHECK(r.sdr10Fail.empty());
  CHECK(r.vrrDropped);
  const auto commits = m.commits();
  CHECK_EQ(commits.size(), size_t{2});
  CHECK(commits[0].vrr);
  CHECK(!commits[1].vrr);
  CHECK_EQ(commits[1].format, commits[0].format);
  CHECK_EQ(m.count(Kind::Test), size_t{1});
  CHECK_EQ(m.count(Kind::StageSdr), size_t{2});
  CHECK_EQ(m.vrrWarnings.size(), size_t{1});
  CHECK(m.vrrWarnings[0] == FormatTier::Sdr10);
}

// XB30 is still tried if XR30 fails its test rather than its commit.
ANDROMEDA_TEST(sdr10VrrTestFailureTriesXB30WithVrr) {
  MockOps m;
  m.testResults = {false, true};

  FormatSequenceParams p = sdr8Params();
  p.bitDepth = 10;
  p.tryVrrOn = true;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(r.sdr10Fail.empty());
  CHECK(r.committedTier == FormatTier::Sdr10);
  CHECK_EQ(r.committedFormat, uint32_t{DRM_FORMAT_XBGR2101010});
  CHECK(!r.vrrDropped);
  CHECK_EQ(m.count(Kind::Test), size_t{2});
  const auto commits = m.commits();
  CHECK_EQ(commits.size(), size_t{1});
  CHECK(commits[0].vrr);
  CHECK_EQ(commits[0].format, uint32_t{DRM_FORMAT_XBGR2101010});
}

// A failed XR30 VRR commit does not try XB30, even when XB30 could commit.
ANDROMEDA_TEST(sdr10CommitFailureDoesNotTryXB30WithVrr) {
  MockOps m;
  m.testResults = {true};
  m.commitResults = {false, true};

  FormatSequenceParams p = sdr8Params();
  p.bitDepth = 10;
  p.tryVrrOn = true;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(r.sdr10Fail.empty());
  CHECK(r.committedTier == FormatTier::Sdr10);
  CHECK_EQ(r.committedFormat, uint32_t{DRM_FORMAT_XRGB2101010});
  CHECK(r.vrrDropped);
  const auto commits = m.commits();
  CHECK_EQ(commits.size(), size_t{2});
  CHECK(commits[0].vrr);
  CHECK(!commits[1].vrr);
  CHECK_EQ(commits[0].format, uint32_t{DRM_FORMAT_XRGB2101010});
  CHECK_EQ(commits[1].format, uint32_t{DRM_FORMAT_XRGB2101010});
  CHECK_EQ(m.count(Kind::Test), size_t{1});
}

// Both failed commits of the selected SDR10 format fall through to SDR8.
ANDROMEDA_TEST(sdr10BothCommitsFailFallsThroughToSdr8) {
  MockOps m;
  m.testResults = {true};
  m.commitResults = {false, false, true};

  FormatSequenceParams p = sdr8Params();
  p.bitDepth = 10;
  p.tryVrrOn = true;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK_EQ(r.sdr10Fail, std::string_view{"10-bit SDR commit rejected by backend"});
  CHECK(r.committedTier == FormatTier::Sdr8);
  CHECK_EQ(r.committedFormat, uint32_t{DRM_FORMAT_XRGB8888});
  CHECK(!r.vrrDropped);
  const auto commits = m.commits();
  CHECK_EQ(commits.size(), size_t{3});
  CHECK(commits[0].vrr);
  CHECK(!commits[1].vrr);
  CHECK(commits[2].vrr);
  CHECK_EQ(commits[0].format, uint32_t{DRM_FORMAT_XRGB2101010});
  CHECK_EQ(commits[1].format, uint32_t{DRM_FORMAT_XRGB2101010});
  CHECK_EQ(commits[2].format, uint32_t{DRM_FORMAT_XRGB8888});
  CHECK_EQ(m.count(Kind::Test), size_t{2});
}

// HDR fail -> SDR10: All HDR formats fail their tests, XB30 SDR10 commits.
ANDROMEDA_TEST(hdrFailFollowedBySdr10Success) {
  MockOps m;
  m.testResults = {false, false, false, true}; // HDR XR30, HDR XB30, SDR10 XR30, SDR10 XB30

  FormatSequenceParams p = sdr8Params();
  p.hdrRequested = true;
  p.imageDescAvailable = true;
  p.bitDepth = 10;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(!r.hdrFail.empty());
  CHECK(r.sdr10Fail.empty());
  CHECK(m.imageDescCleared);
  CHECK_EQ(r.committedFormat, uint32_t{DRM_FORMAT_XBGR2101010});
  CHECK_EQ(m.count(Kind::Commit), size_t{1});
}

// Tests alone pick the tier: With every HDR and SDR10 test failing, the only
// commit is the SDR8 last resort.
ANDROMEDA_TEST(tierTestsDoNotCommit) {
  MockOps m;
  m.testResults = {false, false, false, false, false, false, false, false, true};

  FormatSequenceParams p = sdr8Params();
  p.hdrRequested = true;
  p.imageDescAvailable = true;
  p.bitDepth = 10;
  p.tryVrrOn = true;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(r.committedTier == FormatTier::Sdr8);
  // 2 formats, 2 VRR passes per 10-bit tier, then SDR8.
  CHECK_EQ(m.count(Kind::Test), size_t{9});
  CHECK_EQ(m.count(Kind::Commit), size_t{1});
}

// Worst case: Every test passes and every commit fails, across both modes.
// Each mode spends up to two commits on HDR, two on SDR10, and two on SDR8.
ANDROMEDA_TEST(worstCaseCommitCountIsBounded) {
  static wlr_output_mode preferred{};
  static const andromeda::OutputMode spec{1280, 720, 60000};

  MockOps m;
  m.testResults = {true};
  m.commitResults = {false};

  FormatSequenceParams p = sdr8Params();
  p.hdrRequested = true;
  p.imageDescAvailable = true;
  p.bitDepth = 10;
  p.tryVrrOn = true;
  p.configuredModeSpec = &spec;
  p.preferredMode = &preferred;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(!r.committed);
  CHECK(r.usedModeFallback);
  CHECK_EQ(m.count(Kind::Commit), size_t{12});
}

// Mode fallback: The staged mode cannot commit, the preferred mode retry succeeds.
ANDROMEDA_TEST(modeFallbackRetriesOnPreferredMode) {
  static wlr_output_mode preferred{};

  MockOps m;
  m.testResults = {true};
  m.commitResults = {false, true};

  static const andromeda::OutputMode spec{1280, 720, 60000};
  FormatSequenceParams p = sdr8Params();
  p.configuredModeSpec = &spec;
  p.preferredMode = &preferred;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(r.usedModeFallback);
  CHECK(r.modeFallbackWarnedNow);
  CHECK(m.modeFallbackWarned);
  CHECK(m.stagedMode == &preferred);
}

// Backend rejection must reach the preferred mode before scene building can
// turn the rejected SDR8 swapchain into a retryable rendering failure.
ANDROMEDA_TEST(rejectedSdr8SwapchainReachesPreferredModeBeforeSceneBuild) {
  wlr_output_mode preferred{};
  preferred.width = 3440;
  preferred.height = 1440;
  preferred.refresh = 59973;
  const andromeda::OutputMode spec{3440, 1440, 360097};

  MockOps m;
  m.nonPrimaryFormats = {DRM_FORMAT_XRGB2101010};
  FormatSequenceOps ops = m.ops();
  ops.test = [&] {
    m.calls.push_back({Kind::Test, m.stagedFormat, m.stagedVrr});
    if (m.stagedMode == nullptr) {
      return false;
    }
    CHECK(m.stagedMode == &preferred);
    CHECK_EQ(m.stagedFormat, uint32_t{DRM_FORMAT_XBGR2101010});
    return true;
  };
  ops.stageMode = [&](wlr_output_mode* mode) {
    CHECK(mode == &preferred);
    CHECK_EQ(m.count(Kind::Test), size_t{3});
    CHECK_EQ(m.stagedFormat, uint32_t{DRM_FORMAT_XRGB8888});
    CHECK_EQ(m.count(Kind::Commit), size_t{0});
    m.stagedMode = mode;
  };
  ops.commit = [&] {
    m.calls.push_back({Kind::Commit, m.stagedFormat, m.stagedVrr});
    return m.stagedMode == &preferred ? FormatCommitResult::Committed : FormatCommitResult::Retry;
  };

  FormatSequenceParams p = sdr8Params();
  p.hdrRequested = true;
  p.imageDescAvailable = true;
  p.bitDepth = 10;
  p.configuredModeSpec = &spec;
  p.preferredMode = &preferred;

  const FormatSequenceResult r = runFormatSequence(p, ops);

  CHECK(r.committed);
  CHECK(!r.retry);
  CHECK(r.usedModeFallback);
  CHECK(r.modeFallbackWarnedNow);
  CHECK(m.modeFallbackWarned);
  CHECK(m.stagedMode == &preferred);
  CHECK(r.committedTier == FormatTier::Hdr);
  CHECK_EQ(r.committedFormat, uint32_t{DRM_FORMAT_XBGR2101010});
  CHECK(r.hdrFail.empty());
  CHECK(r.sdr10Fail.empty());
  CHECK_EQ(m.count(Kind::Test), size_t{4});
  CHECK_EQ(m.count(Kind::Commit), size_t{1});
}

// An accepted output state followed by a rendering failure still retries the
// same mode, instead of downgrading to the preferred mode.
ANDROMEDA_TEST(retryableSdr8SceneFailureDoesNotChangeMode) {
  wlr_output_mode preferred{};
  const andromeda::OutputMode spec{3440, 1440, 360097};
  MockOps m;
  m.testResults = {true};
  m.retryCommitIndices = {0};

  FormatSequenceParams p = sdr8Params();
  p.configuredModeSpec = &spec;
  p.preferredMode = &preferred;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(!r.committed);
  CHECK(r.retry);
  CHECK(!r.usedModeFallback);
  CHECK(!m.modeFallbackWarned);
  CHECK(m.stagedMode == nullptr);
  CHECK_EQ(m.count(Kind::Test), size_t{1});
  CHECK_EQ(m.count(Kind::Commit), size_t{1});
}

// Mode fallback reruns the complete HDR -> SDR10 -> SDR8 sequence on the
// preferred mode, and the reasons produced by the first mode do not leak into
// the result. First mode: HDR and SDR10 fail their tests, SDR8 fails to commit.
// Preferred mode: HDR fails its tests, SDR10 commits XB30, so the result
// carries a fresh HDR reason and an empty SDR10 reason.
ANDROMEDA_TEST(modeFallbackRerunsFullSequenceAndResetsReasons) {
  static wlr_output_mode preferred{};

  MockOps m;
  m.testResults = {
      false, false, // Mode 1: HDR XR30, XB30
      false, false, // Mode 1: SDR10 XR30, XB30
      true,         // Mode 1: SDR8 XR24, then commit rejection
      false, false, // Mode 2: HDR XR30, XB30
      false, true,  // Mode 2: SDR10 XR30, XB30
  };
  m.commitResults = {false, true}; // Mode 1: SDR8 XR24. Mode 2: SDR10 XB30.

  static const andromeda::OutputMode spec{1280, 720, 60000};
  FormatSequenceParams p = sdr8Params();
  p.hdrRequested = true;
  p.imageDescAvailable = true;
  p.bitDepth = 10;
  p.configuredModeSpec = &spec;
  p.preferredMode = &preferred;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(r.usedModeFallback);
  CHECK(r.modeFallbackWarnedNow);
  CHECK(m.modeFallbackWarned);
  CHECK(m.stagedMode == &preferred);
  CHECK(m.imageDescCleared);
  CHECK_EQ(r.hdrFail, std::string_view{"backend rejected all 10-bit HDR render formats"});
  CHECK(r.sdr10Fail.empty());
  CHECK(r.committedTier == FormatTier::Sdr10);
  CHECK_EQ(r.committedFormat, uint32_t{DRM_FORMAT_XBGR2101010});
  CHECK_EQ(m.count(Kind::StageHdr), size_t{4});
  CHECK_EQ(m.count(Kind::Test), size_t{9});
  CHECK_EQ(m.count(Kind::Commit), size_t{2});
}

// Mode fallback clears a first-mode SDR10 reason when the preferred mode
// commits SDR10 without HDR configured.
ANDROMEDA_TEST(modeFallbackClearsSdr10ReasonOnPreferredCommit) {
  static wlr_output_mode preferred{};

  MockOps m;
  m.testResults = {false, false, true, true}; // Mode 1: XR30, XB30, XR24. Mode 2: XR30.
  m.commitResults = {false, true};            // Mode 1: XR24. Mode 2: XR30.

  static const andromeda::OutputMode spec{1280, 720, 60000};
  FormatSequenceParams p = sdr8Params();
  p.bitDepth = 10;
  p.configuredModeSpec = &spec;
  p.preferredMode = &preferred;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(r.usedModeFallback);
  CHECK(m.stagedMode == &preferred);
  CHECK(r.hdrFail.empty());
  CHECK(r.sdr10Fail.empty());
  CHECK_EQ(r.committedFormat, uint32_t{DRM_FORMAT_XRGB2101010});
  CHECK_EQ(m.count(Kind::StageHdr), size_t{0});
  CHECK_EQ(m.count(Kind::Commit), size_t{2});
}

// A kernel may refuse to change connector properties without a modeset, so a
// rejected sequence on a kept live mode stages that mode and runs once more.
ANDROMEDA_TEST(rejectedKeptLiveModeRetriesWithTheModeStaged) {
  static wlr_output_mode live{};
  static wlr_output_mode preferred{};
  static const andromeda::OutputMode spec{1280, 720, 60000};

  MockOps m;
  m.testResults = {false, true};

  FormatSequenceParams p = sdr8Params();
  p.configuredModeSpec = &spec;
  p.preferredMode = &preferred;
  p.keptLiveMode = &live;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(r.usedLiveModeRetry);
  CHECK(m.stagedMode == &live);
  CHECK(!r.usedModeFallback);
  CHECK(!m.modeFallbackWarned);
}

ANDROMEDA_TEST(rejectedRetryOnKeptLiveModeFallsBackToPreferredMode) {
  static wlr_output_mode live{};
  static wlr_output_mode preferred{};
  static const andromeda::OutputMode spec{1280, 720, 60000};

  MockOps m;
  m.testResults = {false, false, true};

  FormatSequenceParams p = sdr8Params();
  p.configuredModeSpec = &spec;
  p.preferredMode = &preferred;
  p.keptLiveMode = &live;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(m.stagedMode == &preferred);
  CHECK(r.usedModeFallback);
  CHECK_EQ(m.count(Kind::Test), size_t{3});
}

// A retryable scene failure is not a backend rejection, so it keeps the live
// mode instead of forcing a modeset.
ANDROMEDA_TEST(retryableSceneFailureOnKeptLiveModeDoesNotStageIt) {
  wlr_output_mode live{};
  MockOps m;
  m.testResults = {true};
  m.retryCommitIndices = {0};

  FormatSequenceParams p = sdr8Params();
  p.keptLiveMode = &live;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(!r.committed);
  CHECK(r.retry);
  CHECK(!r.usedLiveModeRetry);
  CHECK(m.stagedMode == nullptr);
  CHECK_EQ(m.count(Kind::Commit), size_t{1});
}

// No preferred mode (headless): Nothing commits, no fallback, uncommitted.
ANDROMEDA_TEST(noPreferredModeYieldsUncommitted) {
  MockOps m;
  m.testResults = {true};
  m.commitResults = {false};

  static const andromeda::OutputMode spec{1280, 720, 60000};
  FormatSequenceParams p = sdr8Params();
  p.configuredModeSpec = &spec;
  p.preferredMode = nullptr;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(!r.committed);
  CHECK(!r.usedModeFallback);
}

// A modeset blocks the compositor for hundreds of ms on eDP, so a refresh-only
// change is tested and committed without one first.
ANDROMEDA_TEST(refreshOnlyChangeCommitsWithoutModeset) {
  MockOps m;
  m.testResults = {true};

  FormatSequenceParams p = sdr8Params();
  p.refreshOnlyChange = true;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(r.refreshPass == RefreshPass::Committed);
  CHECK(m.testModeset == std::vector<bool>{false});
  CHECK(m.commitModeset == std::vector<bool>{false});
}

ANDROMEDA_TEST(rejectedRefreshWithoutModesetRetriesWithModeset) {
  static wlr_output_mode preferred{};
  static const andromeda::OutputMode spec{2880, 1800, 120000};

  MockOps m;
  m.testResults = {false, true};

  FormatSequenceParams p = sdr8Params();
  p.configuredModeSpec = &spec;
  p.preferredMode = &preferred;
  p.refreshOnlyChange = true;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(r.refreshPass == RefreshPass::Rejected);
  CHECK(!r.usedModeFallback);
  CHECK(m.stagedMode == nullptr);
  CHECK(m.testModeset == (std::vector<bool>{false, true}));
  CHECK(m.commitModeset == std::vector<bool>{true});
}

// The other HDR format needs a modeset, so the no-modeset pass ends at the rejected live format and the retry runs the
// full order with a modeset: HDR stays on and is not marked unavailable.
ANDROMEDA_TEST(rejectedHdrRefreshWithoutModesetRetriesLiveFormatWithModeset) {
  MockOps m;
  m.liveFormat = DRM_FORMAT_XRGB2101010;
  m.liveHdr = true;
  m.testResults = {false, true};

  FormatSequenceParams p = sdr8Params();
  p.hdrRequested = true;
  p.imageDescAvailable = true;
  p.hdrWasActive = true;
  p.currentRenderFormat = DRM_FORMAT_XRGB2101010;
  p.bitDepth = 10;
  p.refreshOnlyChange = true;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(r.refreshPass == RefreshPass::Rejected);
  CHECK(r.committedTier == FormatTier::Hdr);
  CHECK_EQ(r.committedFormat, uint32_t{DRM_FORMAT_XRGB2101010});
  CHECK(r.hdrFail.empty());
  CHECK(m.testModeset == (std::vector<bool>{false, true}));
  CHECK(m.commitModeset == std::vector<bool>{true});
}

// The no-modeset pass skips the other HDR format and still reaches the live one without VRR.
ANDROMEDA_TEST(rejectedVrrHdrRefreshWithoutModesetCommitsLiveFormatWithoutVrr) {
  MockOps m;
  m.liveFormat = DRM_FORMAT_XRGB2101010;
  m.liveHdr = true;
  m.testResults = {false, true};

  FormatSequenceParams p = sdr8Params();
  p.hdrRequested = true;
  p.imageDescAvailable = true;
  p.hdrWasActive = true;
  p.currentRenderFormat = DRM_FORMAT_XRGB2101010;
  p.bitDepth = 10;
  p.tryVrrOn = true;
  p.refreshOnlyChange = true;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(r.refreshPass == RefreshPass::Committed);
  CHECK(r.committedTier == FormatTier::Hdr);
  CHECK_EQ(r.committedFormat, uint32_t{DRM_FORMAT_XRGB2101010});
  CHECK(r.vrrDropped);
  CHECK(m.commitModeset == std::vector<bool>{false});
}

// 10-bit was rejected earlier and the output runs XR24: the no-modeset pass skips 10-bit and keeps XR24.
ANDROMEDA_TEST(rejectedSdr10RefreshWithoutModesetKeepsLiveSdr8) {
  MockOps m;
  m.testResults = {true};

  FormatSequenceParams p = sdr8Params();
  p.bitDepth = 10;
  p.refreshOnlyChange = true;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(r.committed);
  CHECK(r.refreshPass == RefreshPass::Committed);
  CHECK(r.committedTier == FormatTier::Sdr8);
  CHECK_EQ(m.count(Kind::Test), size_t{1});
  CHECK(m.commitModeset == std::vector<bool>{false});
}

// A busy plane is no rejection: the next frame retries without a modeset.
ANDROMEDA_TEST(retryableRefreshWithoutModesetDoesNotModeset) {
  MockOps m;
  m.testResults = {true};
  m.retryCommitIndices = {0};

  FormatSequenceParams p = sdr8Params();
  p.refreshOnlyChange = true;

  const FormatSequenceResult r = runFormatSequence(p, m.ops());

  CHECK(!r.committed);
  CHECK(r.retry);
  CHECK(r.refreshPass == RefreshPass::Busy);
  CHECK(m.commitModeset == std::vector<bool>{false});
}

int main() { return RUN_TESTS(); }
