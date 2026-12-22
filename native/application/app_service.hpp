#pragma once

#include "preparation.hpp"
#include "core.hpp"
#include "rendering.hpp"
#include "rhythm.hpp"
#include "wav.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace d2::app {

inline constexpr int kKitSlotCount = 4;

// Sanitize a filename component for Windows safety (EXP-05: reserved names, forbidden chars, trailing dots/spaces).
std::string sanitizeWindowsFileName(const std::string& raw);

// ---------------- SOUND-P4: Multisample Takes & Hit Choices ----------------
enum class TakeKind { Primary, Surface, RelatedBody };

inline std::string_view takeKindName(TakeKind k) noexcept {
    switch (k) {
    case TakeKind::Primary: return "primary";
    case TakeKind::Surface: return "surface";
    case TakeKind::RelatedBody: return "related_body";
    }
    return "primary";
}

inline TakeKind parseTakeKind(std::string_view s) {
    if (s == "primary") return TakeKind::Primary;
    if (s == "surface") return TakeKind::Surface;
    if (s == "related_body") return TakeKind::RelatedBody;
    throw core::EngineError(core::ErrorCode::InputInvalid,
                            "Unsupported takeKind: " + std::string(s));
}

struct Take {
    std::string id;
    TakeKind kind = TakeKind::Primary;
    rendering::ShotPlan plan;
    std::array<std::optional<rendering::LayerPick>, 4> fallbacks{};
    std::shared_ptr<const rendering::PreparedShot> shot;
    double distance = 0.0;
    double affinity = 0.0; // P1 role affinity [0..1] for SOUND-P5.5 C1 weighting
};

struct HitChoice {
    core::Frame anchorFrame = 0;
    std::int64_t tick = 0;
    rhythm::SlotRole role = rhythm::SlotRole::Kick;
    std::uint32_t roleOrdinal = 0;
    std::string takeId;
    std::string planId; // SOUND-P5.5 §5: confirmed choice binds planId, not bare takeId
    double velocity = 0.0;
    double toneAmount = 0.0;
};

struct VariationConfig {
    std::array<int, kKitSlotCount> maxTakes{4, 6, 8, 8};       // takes-v1 caps
    std::array<int, kKitSlotCount> maxTakesV2{8, 12, 16, 16};  // SOUND-P5.5 B3/C1 caps
    std::array<double, kKitSlotCount> bodyShareV50{0.25, 0.35, 0.50, 0.65};
    std::array<double, kKitSlotCount> bodyShareV100{0.45, 0.60, 0.75, 0.85};
    std::array<int, kKitSlotCount> recentHistory{4, 4, 8, 8};
    std::array<double, kKitSlotCount> roleDistScale{1.0, 1.0, 1.15, 1.30}; // Hat x1.15, Texture x1.30
    int maxPlanMultiplier = 3;
    double maxAffinityDrop = 0.15;
    double bodyDistBase = 0.12;
    double bodyDistSlope = 0.24;
    double bodyUnlockVariety = 0.25;
    double altProbScale = 0.85;
    double relatedCondWeight = 0.60;
    double minVarVarietyThreshold = 0.50;
    int minVarHitThreshold = 4;
    double wBand = 0.40;
    double wEarly = 0.20;
    double wDecay = 0.20;
    double wFlatness = 0.10;
    double wPeriodicity = 0.10;
};

struct KitSlot {
    rhythm::SlotRole role = rhythm::SlotRole::Kick;
    std::string candidateId;
    bool locked = false;
    bool bodyLocked = false;
    bool attackLocked = false; // SOUND-P5.5 C2: Lock Attack + Body
    bool filled = false;
    std::uint64_t surfaceRevision = 0;
    std::uint64_t slotRevision = 0; // local per-slot revision (SOUND-P4 §3)
    rendering::ShotPlan plan;
    std::shared_ptr<const rendering::PreparedShot> shot;
    std::vector<Take> takes; // takes[0] is always Primary
};

struct ActiveKit {
    std::string sourceFingerprint;
    core::Frame firstSourceFrame = 0;
    core::Frame endSourceFrame = 0;
    int sampleRate = 48000;
    int channels = 2;
    std::array<KitSlot, kKitSlotCount> slots{};
    std::string kitFingerprint;
    int filledCount = 0;
};

// Recompute canonical kit fingerprint from active slot candidate IDs, takes, and settings hash.
std::string computeKitFingerprint(const ActiveKit& kit, const rendering::MacroSettings& macros);

// Build initial deterministic 4-role ActiveKit from SourceIndex + cached/fresh STN parts.
// `preserveExisting`: internal re-render mode (preserves current primary/takes without marking kitLocked).
ActiveKit buildActiveKit(
    const io::SourceReader &reader, const analysis::SourceIndex &idx,
    const rendering::MacroSettings &macros, std::uint64_t kitSeed, std::uint64_t kitRevision,
    const ActiveKit *previous = nullptr, bool kitLocked = false,
    const std::array<bool, kKitSlotCount> &slotLocks = {},
    const std::vector<std::string> &forcedCandidateIds = {}, core::CancelToken *cancel = nullptr,
    PreparationService *service = nullptr,
    rendering::AssemblyVersion assembly = rendering::AssemblyVersion::LayersV1,
    const std::array<bool, kKitSlotCount> &bodyLocks = {},
    const std::array<std::optional<rendering::ShotPlan>, kKitSlotCount> &forcedPlans = {},
    rendering::ShapeVersion shape = rendering::ShapeVersion::ShapeV1,
    bool preserveExisting = false,
    const rendering::ImprintSettings& imprint = {},
    const std::array<bool, kKitSlotCount>& attackLocks = {},
    bool applyMaterialXyBias = false);

// Plan and lazily prepare ONLY the unique takes actually selected by `pattern`/`resolvedSequence` for `variety`.
// Variety == 0 performs 0 extra shot preparations.
void prepareLoopTakes(
    const io::SourceReader& reader, const analysis::SourceIndex& idx, ActiveKit& kit,
    const rhythm::RhythmPattern& pattern, int bpmMilli, int bars,
    const rendering::MacroSettings& macros, std::uint64_t kitSeed, double variety,
    rendering::VariationVersion variation = rendering::VariationVersion::TakesV2,
    rendering::AssemblyVersion assembly = rendering::AssemblyVersion::LayersV1,
    rendering::ShapeVersion shape = rendering::ShapeVersion::ShapeV1,
    PreparationService* service = nullptr, core::CancelToken* cancel = nullptr,
    const std::vector<HitChoice>* preserveChoices = nullptr,
    bool keepExistingTakePlans = false,
    const VariationConfig& cfg = {},
    const rendering::ImprintSettings& imprint = {},
    const rhythm::ResolvedSequence* resolvedSequence = nullptr);

// Replace a single unlocked slot with another valid candidate (RND-04).
// If bodyLocked or attackLocked (and not full-locked), delegates to replaceSlotSurface.
bool replaceSingleKitSlot(const io::SourceReader &reader, const analysis::SourceIndex &idx,
                          const rendering::MacroSettings &macros, std::uint64_t kitSeed,
                          std::uint64_t kitRevision, rhythm::SlotRole role, ActiveKit &kit,
                          core::ErrorCode &outCode, std::string &outReason,
                          PreparationService *service = nullptr, core::CancelToken *cancel = nullptr,
                          rendering::AssemblyVersion assembly = rendering::AssemblyVersion::LayersV1,
                          rendering::ShapeVersion shape = rendering::ShapeVersion::ShapeV1,
                          const rendering::ImprintSettings& imprint = {},
                          bool applyMaterialXyBias = false);

// Replace ONLY the unlocked auxiliary surface layers while preserving Body (and Attack if attackLocked).
// Returns false with NoAlternative without mutating slot or surfaceRevision if no valid alternative exists.
bool replaceSlotSurface(const io::SourceReader &reader, const analysis::SourceIndex &idx,
                        const rendering::MacroSettings &macros, std::uint64_t kitSeed,
                        rhythm::SlotRole role, ActiveKit &kit, core::ErrorCode &outCode,
                        std::string &outReason, PreparationService *service = nullptr,
                        core::CancelToken *cancel = nullptr,
                        rendering::ShapeVersion shape = rendering::ShapeVersion::ShapeV1,
                        const rendering::ImprintSettings& imprint = {},
                        bool applyMaterialXyBias = false);

struct LoopRenderTimings {
    double loadMs = 0.0;
    double scanMs = 0.0;
    double shortlistMs = 0.0;
    double kitPrepMs = 0.0;
    double loopRenderMs = 0.0;
    double totalMs = 0.0;
};

struct LoopRenderResult {
    bool ok = false;
    core::ErrorCode status = core::ErrorCode::Ok;
    std::string reason;
    drum::Channels loopPcm;
    std::array<drum::Channels, kKitSlotCount> stems; // equal length N, uniform gain (EXP-03)
    bool stemsRendered = true; // false in long-loop preview; export renders stems on demand with commonGain!
    ActiveKit kit;
    rhythm::RhythmPattern pattern;
    rhythm::ResolvedSequence sequence; // SOUND-P5.5 D3: canonical resolved sequence
    std::string catalogVersion;
    int sampleRate = 48000;
    int channels = 2;
    int bpmMilli = 120000;
    int bars = 2;
    std::uint64_t seed = 0;
    std::uint64_t rhythmRevision = 0;
    std::uint64_t kitRevision = 0;
    core::Frame outputFrames = 0;
    double peak = 0.0;
    double commonGain = 1.0;
    std::string variationVersion{rendering::kVariationTakesV2};
    double variety = 0.5;
    std::string imprintVersion{rendering::kImprintOff};
    double imprint = 0.0;
    std::vector<HitChoice> hitChoices;
    LoopRenderTimings timings;
};

// Render a single stem buffer on-demand using exact confirmed hitChoices & commonGain (P5.5 D4).
drum::Channels renderSingleStemFromLoop(const LoopRenderResult& loop, int slotIndex);

// Sample-accurate circular DRUMULIZE loop renderer (NOR-01..07, TIM-01..03, EXP-03, SOUND-P4/P5.5).
// Reuses the exact PreparedShot PCMs inside `kit` (primary and lazily prepared takes).
LoopRenderResult renderDrumulizeLoop(
    const ActiveKit& kit, const rhythm::RhythmPattern& pattern, const std::string& catalogVersion,
    int bpmMilli, int bars, std::uint64_t seed, std::uint64_t rhythmRevision,
    std::uint64_t kitRevision, const rendering::MacroSettings& macros,
    core::CancelToken* cancel = nullptr, double variety = 0.0,
    rendering::VariationVersion variation = rendering::VariationVersion::TakesV2,
    const std::vector<HitChoice>* preserveChoices = nullptr,
    const VariationConfig& cfg = {},
    const rhythm::ResolvedSequence* resolvedSequence = nullptr,
    bool renderStems = true);

struct SessionFileState {
    int schemaVersion = 2;
    core::Mode mode = core::Mode::Drumulize;
    std::string sourcePath;
    std::string sourceFingerprint;
    core::Frame sourceFirstFrame = 0;
    core::Frame sourceEndFrame = -1;
    std::string targetPath;
    std::string targetFingerprint;
    core::Frame targetFirstFrame = 0;
    core::Frame targetEndFrame = -1;
    int sampleRate = 48000;
    int bpmMilli = 120000;
    int bars = 2;
    std::uint64_t rhythmSeed = 42;
    std::uint64_t kitSeed = 42;
    std::uint64_t rhythmRevision = 1;
    std::uint64_t kitRevision = 1;
    std::string catalogVersion;
    std::string rhythmId;
    std::string rhythmHash;
    bool rhythmLocked = false;
    bool kitLocked = false;
    std::array<bool, kKitSlotCount> slotLocks{};
    std::array<std::string, kKitSlotCount> kitCandidateIds{};
    rendering::MacroSettings macros;
    double fidelity = 0.70;
    double sensitivity = 50.0;
    std::string lastExportDir;
    std::string exportFormat = "float32";
    std::string sourceSelectionVersion{analysis::kSelectionMultiV2};
    // SOUND-P2 session persistence (missing on load -> single-v0; unknown -> InputInvalid).
    std::string assemblyVersion{rendering::kAssemblyLayers};
    std::array<bool, kKitSlotCount> bodyLocks{};
    std::array<bool, kKitSlotCount> attackLocks{}; // SOUND-P5.5 C2: Lock Attack + Body
    std::array<std::uint64_t, kKitSlotCount> surfaceRevisions{};
    std::array<std::optional<rendering::ShotPlan>, kKitSlotCount> slotPlans{};
    // SOUND-P3 session persistence (missing on load -> off-v0; unknown -> InputInvalid).
    std::string shapeVersion{rendering::kShapeV1};
    // SOUND-P4 / P5.5 session persistence (missing on load -> off-v0 & 0.0; unknown -> InputInvalid).
    std::string variationVersion{rendering::kVariationTakesV2};
    double variety = 0.5;
    std::array<std::uint64_t, kKitSlotCount> slotRevisions{};
    std::array<std::vector<Take>, kKitSlotCount> slotTakes{};
    std::vector<HitChoice> hitChoices;
    // SOUND-P5 / P5.5 session persistence (missing on load -> off-v0 & 0.0; unknown -> InputInvalid).
    std::string imprintVersion{rendering::kImprintV2};
    double imprint = 0.35;
    // SOUND-P5.5 D: sequence version & resolved sequence (missing on load -> legacy-v0; unknown -> InputInvalid).
    std::string sequenceVersion{rhythm::kSequencePhrase};
    std::optional<rhythm::ResolvedSequence> resolvedSequence;
};

// Save/load reproducible session JSON (SES-05, CLI-05). 64-bit seeds saved as decimal strings.
void saveSessionJson(const std::filesystem::path& path, const SessionFileState& state);
SessionFileState loadSessionJson(const std::filesystem::path& path);

struct BundleExportOptions {
    bool exportLoop = true;
    bool exportKit = false;
    bool exportStems = false;
    bool exportMidi = false;
    bool exportManifest = true;
    io::WavFormat format = io::WavFormat::Float32;
    bool avoidDirCollision = true;
};

struct BundleExportResult {
    bool ok = false;
    std::filesystem::path outputDir;
    std::filesystem::path loopWavPath;
    std::filesystem::path manifestPath;
    std::filesystem::path midiPath;
    std::vector<std::filesystem::path> stemPaths;
    std::vector<std::filesystem::path> kitWavPaths;
    std::vector<std::filesystem::path> variantWavPaths;
    std::vector<std::string> omittedReasons;
    std::string errorMessage;
};

BundleExportResult exportLoopBundle(const std::filesystem::path& baseDir,
                                    const LoopRenderResult& loop,
                                    const rendering::MacroSettings& macros,
                                    const BundleExportOptions& opts);

} // namespace d2::app
