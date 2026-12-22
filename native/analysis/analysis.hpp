#pragma once

#include "core.hpp"
#include "wav.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace d2::analysis {

inline constexpr std::string_view kSelectionLegacy = "legacy-v0";
inline constexpr std::string_view kSelectionMulti = "multi-v1";
inline constexpr std::string_view kSelectionMultiV2 = "multi-v2";
inline constexpr std::string_view kBaseScanVersion = "scan-multi-v2";
inline constexpr std::string_view kFeatureVersion = "src-feat-v2";
inline constexpr std::string_view kResidualVersion = "res-v1";

enum class SelectionVersion { LegacyV0, MultiV1, MultiV2 };

inline std::string_view selectionVersionString(SelectionVersion v) noexcept {
    if (v == SelectionVersion::LegacyV0) return kSelectionLegacy;
    if (v == SelectionVersion::MultiV2) return kSelectionMultiV2;
    return kSelectionMulti;
}

inline SelectionVersion parseSelectionVersion(std::string_view s) {
    if (s.empty() || s == kSelectionLegacy) return SelectionVersion::LegacyV0;
    if (s == kSelectionMulti) return SelectionVersion::MultiV1;
    if (s == kSelectionMultiV2) return SelectionVersion::MultiV2;
    throw core::EngineError(core::ErrorCode::InputInvalid,
                            "Unsupported sourceSelectionVersion: " + std::string(s));
}

enum class ComponentKind : std::uint8_t { Raw = 0, Residual = 1 };

inline std::string_view componentKindString(ComponentKind k) noexcept {
    return (k == ComponentKind::Residual) ? "residual" : "raw";
}

inline ComponentKind parseComponentKind(std::string_view s) {
    if (s.empty() || s == "raw") return ComponentKind::Raw;
    if (s == "residual") return ComponentKind::Residual;
    throw core::EngineError(core::ErrorCode::InputInvalid,
                            "Unsupported componentKind: " + std::string(s));
}

struct TimbreFeatures {
    std::array<double, 4> bandEnergy{}; // sub/low, low-mid, high-mid, high (normalized sum=1)
    double spectralCentroidHz = 0.0;
    double spectralFlatness = 0.0;
};

// Per-10ms lightweight streaming summary (<= 128 bytes/bin for 600s memory budget).
struct CoarseBin {
    std::array<float, 6> bandEnergy{}; // <180, 180-500, 500-1500, 1500-3500, 3500-8000, >=8000 Hz
    std::array<float, 6> bandShare{};  // normalized sum=1 when validSignal != 0
    float totalBandPower = 0.0f;
    float brightRatio = 0.0f;          // share[3] + share[4] + share[5]
    float spectralFlux = 0.0f;         // positive L1 flux on normalized bandShare
    float bandVariation = 0.0f;        // short local band variation
    float localNoiseFloorRms = 0.0f;   // ~1s surrounding 20th-percentile valid RMS floor (P5.5 B2)
    std::uint8_t validSignal = 0;
    std::uint8_t quietSignal = 0;      // >= +6 dB above local floor & RMS > 1e-5, not edge click
    std::uint8_t pad_[2]{};
};
static_assert(sizeof(CoarseBin) <= 128, "CoarseBin must stay <= 128 bytes");

// Immutable single-pass SOURCE base scan (shared across sensitivity/region/macro/mode/TARGET changes).
struct BaseSourceScan {
    std::string contentFingerprint;
    std::string baseScanVersion{kBaseScanVersion};
    core::Frame firstSourceFrame = 0;
    core::Frame endSourceFrame = 0;
    core::Frame decodedOrigin = 0;
    int sourceHz = 48000;
    int engineHz = 48000;
    int channels = 1;
    core::Frame engineFrames = 0;
    bool silent = false;
    double globalMaxRms = 0.0;
    double scanMs = 0.0;
    std::vector<drum::Probe> probes;
    std::vector<CoarseBin> coarse;
    std::vector<int> strongAttackBins; // fixed scan-level attacks for P1.2 truncation boundaries
};

// Detailed multi-resolution SOURCE candidate features (SOUND-P1 §4.2).
// Kept strictly separate from PreparedShot::renderedFeatures (post-render P0 Transfer measurement).
struct SourceFeatures {
    std::array<float, 5> evidence{}; // 0:attack, 1:sustain, 2:friction, 3:tail, 4:transition
    std::array<float, 4> affinity{}; // 0:kick, 1:snare, 2:hat, 3:texture
    std::array<float, 6> bandShare{}; // 180, 500, 1500, 3500, 8000 Hz (capped at 16 kHz)
    std::array<float, 4> decayMs{};   // 180, 800, 3500 Hz boundaries (T20 ms or observed lower bound)
    std::array<bool, 4> decayValid{};
    std::array<bool, 4> decayMeasured{};
    float earlyRatio = 0.0f;
    float centroidHz = 0.0f;
    float flatness = 0.0f;
    float periodicity = 0.0f;
    float stereoCorr = 0.0f;
    float low40to90 = 0.0f;
    float low90to180 = 0.0f;
    float low180to500 = 0.0f;
    float lowStability = 0.0f;
    float observedMs = 0.0f;
    bool periodicityValid = false;
    bool stereoValid = false;
    bool longWindowValid = false;
    bool lowStabilityValid = false;
    bool hasDetailedFeatures = false;
    // Diagnostics
    std::uint8_t evidenceMask = 0;    // bitmask of triggered coarse paths 0..4
    std::uint8_t usedWindowMask = 0;  // bit0:5ms, bit1:10ms, bit2:40ms, bit3:80ms, bit4:160ms
    std::string truncationReason;     // "none", "next_attack", "range_end", "window_limit"
    std::string nearestId;
    float nearestDistance = -1.0f;
    bool nearDuplicate = false;
};

// Positive L1 flux on normalized 6-band distributions (SOUND-P1 §4.2).
[[nodiscard]] inline double positiveFlux(const std::array<float, 6>& prev,
                                         const std::array<float, 6>& now) noexcept {
    double sum = 0.0;
    for (std::size_t b = 0; b < now.size(); ++b) {
        sum += std::max(0.0, static_cast<double>(now[b]) - static_cast<double>(prev[b]));
    }
    return std::clamp(sum, 0.0, 1.0);
}

struct CandidateWindow {
    drum::Channels pcm; // 0.5 s at engineHz, zero-padded outside selected range
    core::Frame base = 0; // signed, relative to selected range start
    int hit = 0; // local index inside pcm
    int zeroPadHeadFrames = 0;
    int zeroPadTailFrames = 0;
};

struct CandidateEntry {
    std::string id;
    bool attack = true;
    int binIndex = 0;
    core::Frame binStartFrame = 0;
    core::Frame impactFrame = 0; // range-relative absolute engine frame
    core::Frame sourceFrame = 0; // absolute original source frame
    double score = 0.0;
    double selectionUtility = 0.0;
    TimbreFeatures timbre;
    SourceFeatures sourceFeatures;
    // SOUND-P5.5 B2: Residual component & quiet-path provenance
    ComponentKind componentKind = ComponentKind::Raw;
    std::string parentCandidateId;
    std::string processingVersion;
    bool isQuietPath = false;
};

struct SelectionDiagnostics {
    int rejectedBelowFloor = 0;
    int rejectedTimeOverlap = 0;
    int rejectedNearTimbre = 0;
    int rejectedBudget = 0;
    int rejectedInsufficientObs = 0;
};

struct SourceIndex {
    std::string contentFingerprint;
    core::Frame firstSourceFrame = 0;
    core::Frame endSourceFrame = 0;
    int sourceHz = 48000;
    int engineHz = 48000;
    int channels = 1;
    core::Frame engineFrames = 0;
    std::vector<drum::Probe> probes;
    std::vector<CandidateEntry> candidates;
    bool silent = false;
    double scanMs = 0.0;
    double shortlistMs = 0.0;
    double measureMs = 0.0;
    double selectMs = 0.0;
    core::Frame decodedOrigin = 0;

    // SOUND-P1 metadata & shared base scan (never deep-copied per selection!)
    std::shared_ptr<const BaseSourceScan> baseScan;
    SelectionVersion selectionVersion = SelectionVersion::MultiV1;
    std::string featureVersion{kFeatureVersion};
    int requestedRegions = 12;
    int effectiveRegions = 12;
    int coarseBudget = 96;
    int detailBudget = 24;
    double sensitivity = 50.0;
    bool hasProtectedIds = false;
    std::string candidatePoolFingerprint; // A1: fingerprint of sorted candidates + intervals + features + scores
    std::array<int, 5> pathPassCounts{};
    int coarseCount = 0;
    int detailedCount = 0;
    int residualCount = 0;
    int quietCoarseCount = 0;
    int nearDuplicateCount = 0;
    std::size_t extraMemoryBytes = 0;
    SelectionDiagnostics diagnostics;
};

struct IndexOptions {
    int regions = 12;
    double sensitivity = 50.0; // 0..100 (MX-07). 50 matches reference thresholds.
    SelectionVersion selection = SelectionVersion::MultiV1;
    std::vector<std::string> protectedCandidateIds; // locked/forced IDs preserved in budget
    bool collectDiagnostics = false;
};

// Optional callback for caching/reusing per-candidate multi-res SourceFeatures (SP1-11).
struct MeasuredCandidate {
    core::Frame impactFrame = 0;
    TimbreFeatures timbre;
    SourceFeatures sourceFeatures;
};
using FeatureProviderFn = std::function<MeasuredCandidate(const drum::Probe& probe,
                                                          const std::string& candidateId,
                                                          bool attack,
                                                          const std::array<float, 5>& coarseEvidence,
                                                          std::uint8_t evidenceMask)>;

// Deterministic candidate ID (PR-05). Never random, never depends on path or sensitivity.
std::string makeCandidateId(const std::string& fingerprint, core::Frame firstSourceFrame,
                            core::Frame endSourceFrame, core::Frame binStartFrame, bool attack,
                            std::string_view analysisVersion = core::kAnalysisVersion);

// Deterministic residual candidate ID (SOUND-P5.5 B2: parent ID + range + componentKind + version).
std::string makeResidualCandidateId(const std::string& parentCandidateId, core::Frame firstFrame,
                                    core::Frame endFrame,
                                    std::string_view processingVersion = kResidualVersion);

// Recompute sensitivity-dependent coarse evidence & role affinities on pure measured SourceFeatures (P5.5 A1).
void finalizeSourceFeatures(SourceFeatures& sf, const std::array<float, 5>& coarseEvidence,
                            std::uint8_t evidenceMask) noexcept;

// Residual component extraction from an overlapping sustain + short friction window (P5.5 B2).
struct ResidualExtractionResult {
    bool valid = false;
    drum::Channels pcm;
    double highRatioBefore = 0.0;
    double highRatioAfter = 0.0;
    double energyRatio = 0.0;
    double changeRatio = 0.0;
    double temporalContrast = 0.0;
    std::string rejectReason;
};

ResidualExtractionResult extractResidualWindow(const drum::Channels& pcm, int fs, int hit,
                                               int obsEnd,
                                               const std::vector<drum::Parts>* stnParts = nullptr);

// Compute deterministic fingerprint of a SourceIndex candidate pool (P5.5 A1).
std::string computeCandidatePoolFingerprint(const SourceIndex& idx);

// Single-pass sequential base scan producing drum::Probe + 10ms CoarseBin summaries (P1.1).
BaseSourceScan scanBaseSource(const io::SourceReader& reader, core::CancelToken* cancel = nullptr,
                              core::Frame blockSize = 8192);

// Measure multi-resolution SOURCE features for a single candidate window (P1.2).
MeasuredCandidate measureSourceCandidate(const io::SourceReader& reader,
                                         const BaseSourceScan& base,
                                         const drum::Probe& probe,
                                         bool attack,
                                         const std::array<float, 5>& coarseEvidence = {},
                                         std::uint8_t evidenceMask = 0);

// Re-select candidates from an existing BaseSourceScan without re-reading the whole file (P1.1/P1.4).
SourceIndex selectFromBaseScan(const io::SourceReader& reader,
                               std::shared_ptr<const BaseSourceScan> base,
                               const IndexOptions& opts = {},
                               core::CancelToken* cancel = nullptr,
                               const FeatureProviderFn& featureProvider = {});

// Fine pairwise distance between two SourceFeatures (SOUND-P1 §5.2, 0 = identical, <=0.08 near-dup).
double sourceFeatureDistance(const SourceFeatures& a, const SourceFeatures& b) noexcept;

// First-pass full scan + candidate selection (dispatches legacy-v0 or multi-v1 per opts.selection).
SourceIndex scanSource(const io::SourceReader& reader, const IndexOptions& opts = {},
                       core::CancelToken* cancel = nullptr);

// Re-selects candidates from existing Probe index without re-decoding (MX-07).
std::vector<CandidateEntry> selectCandidates(const io::SourceReader& reader,
                                             std::span<const drum::Probe> probes,
                                             const IndexOptions& opts = {});

// Gathers a 500ms window around a candidate bin with exact int64 bounds and 0-pad counts (IN-06, AN-05).
CandidateWindow gatherWindow(const io::SourceReader& reader, const drum::Probe& bin, bool attack);

// Computes 4-band energy, centroid, and flatness on energy-summed stereo (prevents antiphase cancel).
TimbreFeatures computeTimbreFeatures(const drum::Channels& pcm, int fs, int onset, int length);

// Multi-band positive spectral flux vs 10ms RMS novelty comparison (AN-02).
struct FluxComparisonRow {
    int binIndex = 0;
    core::Frame startFrame = 0;
    double rms = 0.0;
    double rmsNovelty = 0.0;
    double multiBandFlux = 0.0;
};
std::vector<FluxComparisonRow> analyzeMultiBandFlux(const io::SourceReader& reader,
                                                    core::CancelToken* cancel = nullptr);

// Timbre duplicate cosine distance between two feature vectors (0 = identical).
double timbreDistance(const TimbreFeatures& a, const TimbreFeatures& b) noexcept;

// ---------------- TargetAnalysis Boundary (RS-02, RS-04) ----------------
// Strictly contains NO TARGET PCM buffer and NO file path.
struct TargetEvent {
    core::Frame onsetFrame = 0;
    double strength = 0.0; // normalized 0..1
    std::array<double, 4> bandEnergy{}; // energy-summed L/R, normalized sum=1
    std::array<double, 4> bandDecayMs{}; // T20: time from peak to 1% power (-20 dB) per band (ms) (FIX-04)
    std::array<bool, 4> bandDecayMeasured{}; // false if observation window ended before reaching 1% power
    std::vector<std::array<double, 4>> bandEnvNorm; // 5ms-hop normalized per-band amplitude envelope (RES-03)
    double envHopMs = 5.0;
    double observedMs = 0.0;
    std::vector<std::array<double, 4>> bandPower;
    double totalEnergy = 0.0;
    double attackRatio = 0.0; // early vs tail energy
};

// Each row is centered on onset + n * hop. Samples outside the observation are zero padded.
TargetEvent measureEvent(const drum::Channels& pcm, int fs, int onset, int length);
TargetEvent limitObservation(const TargetEvent& event, double durationMs);

struct TargetFrameBand {
    core::Frame startFrame = 0;
    std::array<double, 4> energy{}; // energy-summed L/R per band
    double totalRms = 0.0;
};

struct TargetAnalysis {
    std::string contentFingerprint;
    int engineHz = 48000;
    int channels = 1;
    core::Frame durationFrames = 0;
    bool silent = false;
    std::vector<TargetEvent> events;
    std::vector<TargetFrameBand> envelope;
};

// Extracts TargetAnalysis from a TARGET SourceReader (RS-02, RS-04).
TargetAnalysis analyzeTarget(const io::SourceReader& targetReader,
                             core::CancelToken* cancel = nullptr);

} // namespace d2::analysis
