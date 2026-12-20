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

struct KitSlot {
    rhythm::SlotRole role = rhythm::SlotRole::Kick;
    std::string candidateId;
    bool locked = false;
    bool bodyLocked = false;
    bool filled = false;
    std::uint64_t surfaceRevision = 0;
    rendering::ShotPlan plan;
    std::shared_ptr<const rendering::PreparedShot> shot;
};

struct ActiveKit {
    std::string sourceFingerprint;
    int sampleRate = 48000;
    int channels = 2;
    std::array<KitSlot, kKitSlotCount> slots{};
    std::string kitFingerprint;
    int filledCount = 0;
};

// Recompute canonical kit fingerprint from active slot candidate IDs + settings hash.
std::string computeKitFingerprint(const ActiveKit& kit, const rendering::MacroSettings& macros);

// Build initial deterministic 4-role ActiveKit from SourceIndex + cached/fresh STN parts.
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
    rendering::ShapeVersion shape = rendering::ShapeVersion::ShapeV1);

// Replace a single unlocked slot with another valid candidate (RND-04).
// If bodyLocked (and not full-locked), delegates to replaceSlotSurface (SOUND-P2 §4).
bool replaceSingleKitSlot(const io::SourceReader &reader, const analysis::SourceIndex &idx,
                          const rendering::MacroSettings &macros, std::uint64_t kitSeed,
                          std::uint64_t kitRevision, rhythm::SlotRole role, ActiveKit &kit,
                          core::ErrorCode &outCode, std::string &outReason,
                          PreparationService *service = nullptr, core::CancelToken *cancel = nullptr,
                          rendering::AssemblyVersion assembly = rendering::AssemblyVersion::LayersV1,
                          rendering::ShapeVersion shape = rendering::ShapeVersion::ShapeV1);

// Replace ONLY the auxiliary surface layers (Attack/Texture/Tail) while preserving Body ID (SOUND-P2 §4).
// Returns false with NoAlternative without mutating slot or surfaceRevision if no valid alternative exists.
bool replaceSlotSurface(const io::SourceReader &reader, const analysis::SourceIndex &idx,
                        const rendering::MacroSettings &macros, std::uint64_t kitSeed,
                        rhythm::SlotRole role, ActiveKit &kit, core::ErrorCode &outCode,
                        std::string &outReason, PreparationService *service = nullptr,
                        core::CancelToken *cancel = nullptr,
                        rendering::ShapeVersion shape = rendering::ShapeVersion::ShapeV1);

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
    ActiveKit kit;
    rhythm::RhythmPattern pattern;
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
    LoopRenderTimings timings;
};

// Sample-accurate circular DRUMULIZE loop renderer (NOR-01..07, TIM-01..03, EXP-03).
// Reuses the exact PreparedShot PCMs inside `kit`.
LoopRenderResult renderDrumulizeLoop(const ActiveKit& kit, const rhythm::RhythmPattern& pattern,
                                     const std::string& catalogVersion, int bpmMilli, int bars,
                                     std::uint64_t seed, std::uint64_t rhythmRevision,
                                     std::uint64_t kitRevision,
                                     const rendering::MacroSettings& macros,
                                     core::CancelToken* cancel = nullptr);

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
    std::string sourceSelectionVersion{analysis::kSelectionMulti};
    // SOUND-P2 session persistence (missing on load -> single-v0; unknown -> InputInvalid).
    std::string assemblyVersion{rendering::kAssemblyLayers};
    std::array<bool, kKitSlotCount> bodyLocks{};
    std::array<std::uint64_t, kKitSlotCount> surfaceRevisions{};
    std::array<std::optional<rendering::ShotPlan>, kKitSlotCount> slotPlans{};
    // SOUND-P3 session persistence (missing on load -> off-v0; unknown -> InputInvalid).
    std::string shapeVersion{rendering::kShapeV1};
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
    std::vector<std::string> omittedReasons;
    std::string errorMessage;
};

BundleExportResult exportLoopBundle(const std::filesystem::path& baseDir,
                                    const LoopRenderResult& loop,
                                    const rendering::MacroSettings& macros,
                                    const BundleExportOptions& opts);

} // namespace d2::app
