#pragma once

#include "analysis.hpp"
#include "rendering.hpp"
#include "wav.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

namespace d2::rendering {

// Exact SOUND-P5 §4 linear-power selective gap fill gain.
// `goal`, `current`, `donor`, `floorPower` are linear powers on the same window/level basis.
// `m` and `confidence` are in [0, 1].
[[nodiscard]] inline double fillGain(double goal, double current, double donor, double floorPower,
                                     double m, double confidence) noexcept {
    if (!(goal > floorPower && donor > floorPower && current >= 0.0)) return 0.0;
    const double gate = std::clamp((0.5 - current / goal) * 5.0, 0.0, 1.0);
    const double missing = std::max(0.0, goal - current);
    return m * confidence * gate * std::min(1.0, std::sqrt(missing / donor));
}

// SOURCE-level cached kit common timbre contour (300 Hz .. 8 kHz, clamped +-1.5 dB, SOUND-P5 §2).
struct CommonKitEnvelope {
    std::string version{kCommonEnvV1};
    std::vector<std::string> sourceCandidateIds;
    std::array<double, 32> deltaDb{};
    std::array<bool, 32> valid{};
    int distinctCount = 0;
    std::string fingerprint;
};

// SOURCE-only role spectral-temporal power share median goal (no TARGET / no external templates, SOUND-P5 §4).
struct RoleGapGoal {
    int roleIndex = 0;
    bool valid = false;
    std::vector<std::string> referenceCandidateIds;
    // 3 time windows post-onset: [0]=5..25ms, [1]=25..80ms, [2]=80ms+
    std::array<std::array<double, 32>, 3> bandShareMedian{};
    std::array<bool, 3> windowValid{};
    // Kick-only low-band shares (< 180 Hz): [0]=40..90Hz, [1]=90..180Hz
    std::array<double, 2> lowShareMedian{};
    bool lowValid = false;
};

// Immutable P5 donor plan chosen independently of current Imprint amount `m` (SOUND-P5 §2.4 & §5).
struct ImprintPlan {
    std::string imprintVersion{kImprintV2};
    std::string imprintFingerprint;
    std::optional<ImprintRange> envelopeDonor;
    std::optional<ImprintRange> fillDonor;
    std::optional<ImprintRange> lowDonor; // SOUND-P5.5 A2: independent Kick low-end donor
    std::vector<std::string> commonCandidateIds;
    std::string omittedReason;
    std::string lowOmittedReason;
};

// Compute canonical P5 donor/plan fingerprint (separate from P2 planId!).
std::string computeImprintFingerprint(const std::string& sourceFingerprint,
                                      core::Frame firstSourceFrame, core::Frame endSourceFrame,
                                      int engineHz, const ImprintPlan& plan,
                                      const CommonKitEnvelope* commonEnv, bool bodyLocked);

// Build SOURCE-only common timbre contour from up to 6 temporally separated candidates (>= 3 required).
CommonKitEnvelope computeCommonKitEnvelope(const io::SourceReader& reader,
                                           const analysis::SourceIndex& idx,
                                           const analysis::BaseSourceScan* baseScan = nullptr,
                                           core::CancelToken* cancel = nullptr);

// Build SOURCE-only role gap goal from up to 3 temporally separated candidates (>= 2 required).
RoleGapGoal computeRoleGapGoal(const io::SourceReader& reader, const analysis::SourceIndex& idx,
                               int roleIndex, const analysis::BaseSourceScan* baseScan = nullptr,
                               core::CancelToken* cancel = nullptr);

// Select clean, non-overlapping SOURCE envelope donor (1) and gap-fill donor (<=1) independently of `m`.
// Uses fixed reference m=0.35 for gap-fill ranking so donor choices stay stable while dragging Imprint!
ImprintPlan planShotImprint(const io::SourceReader& reader, const analysis::SourceIndex& idx,
                            const PreparedShot& preP5Shot, const ShotPlan& shotPlan,
                            const CommonKitEnvelope* commonEnv, const RoleGapGoal* roleGoal,
                            const analysis::BaseSourceScan* baseScan = nullptr,
                            const std::optional<ImprintRange>& preferredEnvelopeDonor = std::nullopt,
                            core::CancelToken* cancel = nullptr,
                            ImprintVersion version = ImprintVersion::ImprintV2);

// Apply P5.2 (attack-preserving time-varying ERB envelope transfer) + P5.3 (selective TF gap filling)
// to a post-P3 PreparedShot using clean SOURCE donor ranges only.
// Exact bypass when settings.version == OffV0 or settings.amount <= 0.
PreparedShot applyShotImprint(const io::SourceReader& reader, const PreparedShot& inputShot,
                              const ShotPlan& shotPlan, const ImprintPlan& imprintPlan,
                              const ImprintSettings& settings,
                              const CommonKitEnvelope* commonEnv = nullptr,
                              const RoleGapGoal* roleGoal = nullptr, bool useCommonTerm = true,
                              core::CancelToken* cancel = nullptr,
                              std::atomic<size_t>* measurementCalls = nullptr);

} // namespace d2::rendering
