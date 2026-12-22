#pragma once

#include "analysis.hpp"
#include "core.hpp"
#include "wav.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace d2::rendering {

struct MacroSettings {
    double identity = 0.55; // 0..1 (MX-01)
    double punch = 0.60;    // 0..1 (MX-03)
    double decay = 0.40;    // 0..1 (MX-03)
    double character = 0.50; // 0..1 (MX-02)
    double dirt = 0.0;      // 0..1 (MX-04, 0 = bypass)
    double materialX = 0.0; // -1..1 (MX-05)
    double materialY = 0.0; // -1..1 (MX-05)

    drum::Settings toLabSettings() const noexcept {
        return {identity, punch, decay};
    }

    bool operator==(const MacroSettings &) const = default;
    std::string hash() const;
};

// Strict fidelity validator (FIX-03): accepts strictly finite [0.0, 1.0]. Never guesses 70 -> 0.70.
double validateFidelity(double x);

// ---------------- SOUND-P4 / P5.5: Multisample Variation & Velocity Tone ----------------
inline constexpr std::string_view kVariationOff = "off-v0";
inline constexpr std::string_view kVariationTakes = "takes-v1";
inline constexpr std::string_view kVariationTakesV2 = "takes-v2";

enum class VariationVersion { OffV0, TakesV1, TakesV2 };

inline std::string_view variationVersionString(VariationVersion v) noexcept {
    if (v == VariationVersion::OffV0) return kVariationOff;
    if (v == VariationVersion::TakesV2) return kVariationTakesV2;
    return kVariationTakes;
}

inline VariationVersion parseVariationVersion(std::string_view s) {
    if (s == kVariationOff) return VariationVersion::OffV0;
    if (s == kVariationTakes) return VariationVersion::TakesV1;
    if (s == kVariationTakesV2) return VariationVersion::TakesV2;
    throw core::EngineError(core::ErrorCode::InputInvalid,
                            "Unsupported variationVersion: " + std::string(s));
}

inline double validateVariety(double x) {
    if (!std::isfinite(x) || x < 0.0 || x > 1.0) {
        throw core::EngineError(core::ErrorCode::InputInvalid,
                                "VARIETY must be finite in [0.0, 1.0]");
    }
    return x;
}

// Velocity-to-tone control separated from PCM amplitude (SOUND-P4 §4).
[[nodiscard]] inline double hitTone(double velocity, double variety) noexcept {
    constexpr double pivot = 0.65;
    const double v = std::clamp(velocity, 0.0, 1.0);
    const double var = std::clamp(variety, 0.0, 1.0);
    const double span = (v < pivot) ? pivot : (1.0 - pivot);
    return var * (v - pivot) / span;
}

// Apply P4.3 velocity-dependent 3-band timbre response (without multiplying overall velocity gain!).
// Bypasses completely when variety <= 0 or velocity <= 0.
drum::Channels shapeHitByVelocity(const drum::Channels& pcm, int fs, int leadFrames, int roleIndex,
                                  double velocity, double variety);

// Relative amplitude correction before attack ramp, band balance and safety limits.
double envelopeDeltaDb(double source, double target) noexcept;

// Recommended one-shot render length honoring decay (DSP-03, KIT-06: 200ms .. 500ms).
int shotLengthForDecay(int fs, double decay) noexcept;

// ---------------- SOUND-P2: Layered Source Shot Assembly (P2.1 / P2.2) ----------------
inline constexpr std::string_view kAssemblySingle = "single-v0";
inline constexpr std::string_view kAssemblyLayers = "layers-v1";

enum class AssemblyVersion { SingleV0, LayersV1 };

inline std::string_view assemblyVersionString(AssemblyVersion v) noexcept {
    return (v == AssemblyVersion::SingleV0) ? kAssemblySingle : kAssemblyLayers;
}

inline AssemblyVersion parseAssemblyVersion(std::string_view s) {
    if (s == kAssemblySingle) return AssemblyVersion::SingleV0;
    if (s == kAssemblyLayers) return AssemblyVersion::LayersV1;
    throw core::EngineError(core::ErrorCode::InputInvalid,
                            "Unsupported assemblyVersion: " + std::string(s));
}

enum class Layer : int { Body = 0, Attack = 1, Texture = 2, Tail = 3 };

inline std::string_view layerName(Layer l) noexcept {
    switch (l) {
    case Layer::Body: return "body";
    case Layer::Attack: return "attack";
    case Layer::Texture: return "texture";
    case Layer::Tail: return "tail";
    }
    return "body";
}

struct LayerPick {
    Layer layer = Layer::Body;
    std::string candidateId;
    core::Frame first = 0;       // engine frames, range-relative [first, end)
    core::Frame end = 0;         // engine frames, range-relative [first, end)
    core::Frame sourceFirst = 0; // original file absolute frames [sourceFirst, sourceEnd)
    core::Frame sourceEnd = 0;
    int offset = 0;              // destination relative to impact, in frames
    double gainDb = 0.0;
    int fadeIn = 0;              // frames
    int fadeOut = 0;             // frames
    analysis::ComponentKind componentKind = analysis::ComponentKind::Raw;
    std::string processingVersion;

    bool operator==(const LayerPick&) const = default;
};

struct ShotPlan {
    std::string bodyId;
    std::string planId;
    std::string assemblyVersion{kAssemblyLayers};
    int roleIndex = 0; // 0=Kick, 1=Snare, 2=Hat, 3=Texture
    std::array<std::optional<LayerPick>, 4> layers{};
    std::uint64_t surfaceRevision = 0;
    bool bodyLocked = false;
    bool attackLocked = false; // SOUND-P5.5 C2: Lock Attack + Body

    bool hasAuxiliaryLayers() const noexcept {
        return layers[1].has_value() || layers[2].has_value() || layers[3].has_value();
    }
    bool operator==(const ShotPlan&) const = default;
};

struct AssemblyConfig {
    double minLayerScore = 0.55;
    double minGainOverBody = 0.15;
    double attackTargetDb = -3.0;
    double textureTargetDb = -12.0;
    double tailTargetDb = -15.0;
    double maxAuxBoostDb = 6.0;
    double maxLowCancelDb = 3.0;
};

// Recompute canonical planId (independent of bodyLocked so locking alone preserves PCM cache key!).
std::string computePlanId(const std::string& sourceFingerprint, core::Frame firstSourceFrame,
                          core::Frame endSourceFrame, int engineHz, const ShotPlan& plan);

// Plan layered assembly for a chosen Body candidate from SourceIndex::candidates (P2.1).
// Returns primary plan + optional 1 fallback pick per auxiliary layer (for P2.2 silent/cancel retry).
struct ShotPlanCandidates {
    ShotPlan plan;
    std::array<std::optional<LayerPick>, 4> fallbacks{};
};

// Material XY selection bias helper (SOUND-P5.5 C2): returns bonus in [0, 0.10], 0 at center.
double materialXySelectionBonus(const analysis::CandidateEntry& c, double materialX,
                                double materialY) noexcept;

ShotPlanCandidates planShot(const analysis::SourceIndex& idx, const analysis::CandidateEntry& body,
                            int roleIndex, std::uint64_t kitSeed = 42, std::uint64_t surfaceRevision = 0,
                            bool replaceSurface = false, const ShotPlan* previousPlan = nullptr,
                            const AssemblyConfig& cfg = {},
                            const MacroSettings* selectionXyBias = nullptr);

// ---------------- SOUND-P5 / P5.5: Source-Only Spectral Imprint & Selective Gap Fill ----------------
inline constexpr std::string_view kImprintOff = "off-v0";
inline constexpr std::string_view kImprintV1 = "imprint-v1";
inline constexpr std::string_view kImprintV2 = "imprint-v2";
inline constexpr std::string_view kCommonEnvV1 = "common-v1";

enum class ImprintVersion { OffV0, ImprintV1, ImprintV2 };

inline std::string_view imprintVersionString(ImprintVersion v) noexcept {
    if (v == ImprintVersion::OffV0) return kImprintOff;
    if (v == ImprintVersion::ImprintV2) return kImprintV2;
    return kImprintV1;
}

inline ImprintVersion parseImprintVersion(std::string_view s) {
    if (s == kImprintOff) return ImprintVersion::OffV0;
    if (s == kImprintV1) return ImprintVersion::ImprintV1;
    if (s == kImprintV2) return ImprintVersion::ImprintV2;
    throw core::EngineError(core::ErrorCode::InputInvalid,
                            "Unsupported imprintVersion: " + std::string(s));
}

inline double validateImprint(double x) {
    if (!std::isfinite(x) || x < 0.0 || x > 1.0) {
        throw core::EngineError(core::ErrorCode::InputInvalid,
                                "IMPRINT must be finite in [0.0, 1.0]");
    }
    return x;
}

struct ImprintSettings {
    ImprintVersion version = ImprintVersion::OffV0;
    double amount = 0.0; // finite [0, 1]

    bool active() const noexcept {
        return version != ImprintVersion::OffV0 && std::isfinite(amount) && amount > 1e-9;
    }
    bool operator==(const ImprintSettings&) const = default;
};

struct ImprintRange {
    std::string candidateId;
    core::Frame first = 0;       // range-relative engine frames [first, end)
    core::Frame end = 0;
    core::Frame sourceFirst = 0; // original file absolute frames
    core::Frame sourceEnd = 0;

    bool valid() const noexcept { return !candidateId.empty() && end > first; }
    bool operator==(const ImprintRange&) const = default;
};

struct ImprintReport {
    std::string imprintVersion{kImprintOff};
    double amount = 0.0;
    std::string imprintFingerprint;
    std::optional<ImprintRange> envelopeDonor;
    std::optional<ImprintRange> fillDonor;
    std::optional<ImprintRange> lowDonor; // SOUND-P5.5 A2: independent Kick low donor
    std::vector<std::string> commonCandidateIds;
    std::vector<int> filledErbBands;
    double deficitBefore = 0.0;
    double deficitAfter = 0.0;
    double lowBefore = 0.0;
    double lowAfter = 0.0;
    bool envelopeApplied = false;
    bool fillApplied = false;
    bool lowFillApplied = false;
    std::string omittedReason;
    std::string lowOmittedReason;

    bool operator==(const ImprintReport&) const = default;
};

// Canonical immutable one-shot consumed identically by DRUMULIZE, RESYNTH, and KIT export (FIX-02, KIT-08).
struct PreparedShot {
    std::string candidateId;
    std::string sourceFingerprint;
    int sampleRate = 48000;
    int channels = 1;
    core::Frame impactFrame = 0; // range-relative absolute source frame
    int leadFrames = 0;
    int lengthFrames = 0;
    int latencyFrames = 0;
    MacroSettings settings;
    analysis::TargetEvent renderedFeatures;
    std::string settingsHash;
    drum::Channels pcm;
    double activeRms = 0.0;
    double peak = 0.0;
    bool attack = true;
    analysis::TimbreFeatures timbre;
    ShotPlan plan; // populated for SOUND-P2 layered shots (empty layers = single-v0 / single material)
    std::string shapeVersion{"off-v0"}; // SOUND-P3 shape version applied ("off-v0" | "shape-v1")
    ImprintReport imprintReport;        // SOUND-P5 imprint provenance (default off-v0)
};

// Contributor inputs for P2.2 assembly (from existing PreparationService component cache).
struct LayerContributor {
    std::string candidateId;
    core::Frame base = 0;
    int hitFrame = 0;
    int headPad = 0;
    int tailPad = 0;
    const std::vector<drum::Parts>* parts = nullptr;
};

// Assemble Body PreparedShot + auxiliary contributors into a coherent single-hit PreparedShot (P2.2).
// Re-measures activeRms, peak, lengthFrames, renderedFeatures from assembled PCM.
PreparedShot assembleShot(const PreparedShot& bodyShot, const ShotPlan& requestedPlan,
                          std::span<const LayerContributor> contributors,
                          const std::array<std::optional<LayerPick>, 4>& fallbacks = {},
                          const AssemblyConfig& cfg = {},
                          std::atomic<size_t>* measurementCalls = nullptr);

// Render an isolated single layer (or full assembled shot when layer == std::nullopt) at exact
// assembled position, fade, and gain for on-demand audition (P2.3).
drum::Channels renderLayerAudition(const PreparedShot& bodyShot, const ShotPlan& plan,
                                   std::span<const LayerContributor> contributors,
                                   std::optional<Layer> onlyLayer,
                                   const AssemblyConfig& cfg = {});

// Build a canonical PreparedShot from SOURCE window + immutable STN parts + MacroSettings.
PreparedShot prepareShot(const std::string &candidateId, const std::string &sourceFingerprint,
                         bool attack, const analysis::CandidateWindow &w,
                         const std::vector<drum::Parts> &parts, int fs, const MacroSettings &settings,
                         const analysis::TimbreFeatures &timbre, int lengthFrames = 0,
                         std::atomic<size_t> *measurementCalls = nullptr);

struct VariantSet {
    std::array<drum::Channels, 4> buffers; // A=0, B=1, C=2, D=3
    std::array<double, 4> rawPeaks{};
    std::array<double, 4> rawRms{}; // active 100ms post-onset RMS
    int lengthFrames = 0;
    int leadFrames = 0;
};

struct AuditionResult {
    std::array<drum::Channels, 4> matched;
    std::array<double, 4> matchedGains{};
    bool valid = false; // false if any variant active RMS < 1e-8 (no silence amplification)
};

// Produces A/B/C/D at the exact same window/hit/length. C calls preserved drum::preview (PV-01..03).
VariantSet renderABCDVariants(const analysis::CandidateWindow& w,
                              const std::vector<drum::Parts>& parts, int fs,
                              const drum::Settings& settings, int lengthFrames = 0);

// Separate audition-only loudness matching copy; never mutates input VariantSet (PV-04, AR-04).
AuditionResult matchAuditionLoudness(const VariantSet& prod, int fs);

// Applies Material XY + Character + Dirt to a candidate's STN parts (MX-01..08).
// Note: when materialX==0, materialY==0, dirt==0, and character==0.5, output preserves Lab C.
drum::Channels renderMaterial(const analysis::CandidateWindow& w,
                              const std::vector<drum::Parts>& parts, int fs,
                              const MacroSettings& settings, int lengthFrames = 0);

// Material direction diagnostic helper (MX-08): evaluates one isolated corner direction.
enum class MaterialDirection { Auto, Mechanical, Digital, Degraded, Alien };
drum::Channels renderSingleDirection(const analysis::CandidateWindow& w,
                                     const std::vector<drum::Parts>& parts, int fs,
                                     MaterialDirection dir, double amount,
                                     const MacroSettings& baseSettings, int lengthFrames = 0);

// ---------------- RESYNTH Boundary (RS-01..08, MX-06) ----------------
struct SourceMaterial {
    std::string candidateId;
    std::string planId;
    std::string sourceFingerprint;
    core::Frame impactFrame = 0;
    int localHit = 0;
    bool attack = true;
    std::vector<drum::Parts> parts; // immutable STN decomposition from SOURCE only
    analysis::TimbreFeatures timbre;
    std::array<double, 24> descriptor24{};
    bool hasDescriptor24 = false;
    bool silent = false;
    // Optional pre-built shared PreparedShot (FIX-02: exact parity with DRUMULIZE & KIT).
    std::shared_ptr<const PreparedShot> prepared;
    int zeroPadTailFrames = 0;
};

struct MatchDistance {
    std::array<double, 4> terms{};
    std::array<bool, 4> valid{};
    double commonMs = 0.0;
    double score = 0.0;
};
MatchDistance compareEvents(const analysis::TargetEvent &source, const analysis::TargetEvent &target);
struct ResynthEventReport {
    core::Frame targetOnsetFrame = 0;
    core::Frame outputOnsetFrame = 0;
    std::string chosenCandidateId;
    std::string chosenPlanId;
    double matchError = 0.0;
    double appliedStrength = 0.0;
    std::array<double, 4> targetBandDecayMs{};
    std::array<bool, 4> targetBandDecayMeasured{};
    MatchDistance distance;
    double minDb = 0, maxDb = 0;
    std::string bestCandidateId;
    std::string bestPlanId;
    double bestMatchError = 0.0;
    ImprintReport imprintReport;
};

struct ResynthResult {
    drum::Channels pcm; // exact wall-clock length scaled to engine fs
    bool ok = false;
    core::ErrorCode status = core::ErrorCode::Ok;
    std::string reason;
    std::vector<ResynthEventReport> placements;
    double peak = 0.0;
};

// Optional lazy surface-variant provider for repeated Transfer Bodies (SOUND-P5.5 A4).
using TransferSurfaceProviderFn =
    std::function<std::vector<SourceMaterial>(const SourceMaterial& bestMat, int maxVariants)>;

// Strictly consumes TargetAnalysis (NO TARGET PCM/path) + SOURCE materials only.
ResynthResult renderResynth(const analysis::TargetAnalysis& target,
                            std::span<const SourceMaterial> sourcePool, int fs, double fidelity,
                            const MacroSettings& settings, core::CancelToken* cancel = nullptr,
                            double variety = 0.0, std::uint64_t variationSeed = 42,
                            const TransferSurfaceProviderFn& surfaceProvider = {});

// ---------------- KIT Export (EX-01, EX-04, EX-05) ----------------
struct KitExportItem {
    std::string candidateId;
    bool attack = true;
    core::Frame impactFrame = 0;
    int leadFrames = 0;
    drum::Channels pcm;
    int sampleRate = 48000;
    ShotPlan plan;
    ImprintReport imprintReport;
};

struct KitExportResult {
    std::vector<io::WavWriteResult> files;
    std::filesystem::path sidecarJsonPath;
    bool allVerified = false;
};

KitExportResult exportKit(const std::filesystem::path& outputDir,
                          std::span<const KitExportItem> items,
                          io::WavFormat format = io::WavFormat::Float32,
                          const std::string& sourceFingerprint = {},
                          const MacroSettings& settings = {},
                          bool avoidDirCollision = false);

} // namespace d2::rendering
