#pragma once

#include "platform/output_id.h"

#include <cstdint>
#include <optional>
#include <utility>

namespace wayland {

  struct Presentation {
    OutputId output = OutputId::None;
    std::uint64_t timeNs = 0;
    std::uint32_t refreshNs = 0;
    std::uint64_t sequence = 0;
  };

  struct PresentationRun {
    std::uint32_t presented = 0;
    std::uint32_t discarded = 0;
    std::uint32_t stateDiscards = 0;
    std::uint32_t missingOutput = 0;
    std::uint32_t sequencePairs = 0;
    std::uint32_t estimatedPairs = 0;
    std::uint32_t unknownPairs = 0;
    // Pairs where the compositor reported neither refresh nor sequence (headless, VRR): no gap can be measured.
    std::uint32_t untimedPairs = 0;
    std::uint64_t sequenceGaps = 0;
    std::uint64_t estimatedGaps = 0;
    OutputId output = OutputId::None;
    bool mixed = false;

    void present(Presentation sample, bool afterIdle) {
      ++presented;
      if (sample.output == OutputId::None) {
        ++missingOutput;
      } else if (output == OutputId::None) {
        output = sample.output;
      } else if (output != sample.output) {
        mixed = true;
      }

      const auto prior = std::exchange(previous, sample);
      if (afterIdle || !prior) {
        return;
      }
      if (sample.output == OutputId::None || sample.output != prior->output || sample.timeNs <= prior->timeNs) {
        ++unknownPairs;
      } else if (sample.sequence && prior->sequence) {
        if (sample.sequence <= prior->sequence) {
          ++unknownPairs;
          return;
        }
        ++sequencePairs;
        sequenceGaps += sample.sequence - prior->sequence - 1;
      } else if (sample.refreshNs && sample.refreshNs == prior->refreshNs) {
        ++estimatedPairs;
        const auto elapsed = sample.timeNs - prior->timeNs;
        const auto ticks = elapsed / sample.refreshNs + (2 * (elapsed % sample.refreshNs) >= sample.refreshNs);
        if (ticks > 1) {
          estimatedGaps += ticks - 1;
        }
      } else if (!sample.refreshNs && !prior->refreshNs && !sample.sequence && !prior->sequence) {
        ++untimedPairs;
      } else {
        ++unknownPairs;
      }
    }

    void discard(bool stateCommit) {
      if (stateCommit) {
        ++stateDiscards;
      } else {
        ++discarded;
      }
      previous.reset();
    }

    // The legacy Files diagnostic includes discards and estimated gaps, not proof of deadline misses.
    [[nodiscard]] std::optional<std::uint64_t> knownMisses() const {
      if (!sequencePairs && !estimatedPairs && !untimedPairs && !discarded) {
        return std::nullopt;
      }
      return sequenceGaps + estimatedGaps + discarded;
    }

    [[nodiscard]] std::optional<std::uint64_t> missed() const {
      return unknownPairs || untimedPairs || missingOutput ? std::nullopt : knownMisses();
    }

  private:
    std::optional<Presentation> previous;
  };

} // namespace wayland
