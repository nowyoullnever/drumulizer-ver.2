#pragma once

#include "analysis.hpp"
#include "core.hpp"
#include "wav.hpp"

#include <array>
#include <filesystem>
#include <memory>
#include <string>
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

// Relative amplitude correction before attack ramp, band balance and safety limits.
double envelopeDeltaDb(double source, double target) noexcept;

// Recommended one-shot render length honoring decay (DSP-03, KIT-06: 200ms .. 500ms).
int shotLengthForDecay(int fs, double decay) noexcept;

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
};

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
    double matchError = 0.0;
    double appliedStrength = 0.0;
    std::array<double, 4> targetBandDecayMs{};
    std::array<bool, 4> targetBandDecayMeasured{};
    MatchDistance distance;
    double minDb = 0, maxDb = 0;
};

struct ResynthResult {
    drum::Channels pcm; // exact wall-clock length scaled to engine fs
    bool ok = false;
    core::ErrorCode status = core::ErrorCode::Ok;
    std::string reason;
    std::vector<ResynthEventReport> placements;
    double peak = 0.0;
};

// Strictly consumes TargetAnalysis (NO TARGET PCM/path) + SOURCE materials only.
ResynthResult renderResynth(const analysis::TargetAnalysis& target,
                            std::span<const SourceMaterial> sourcePool, int fs, double fidelity,
                            const MacroSettings& settings, core::CancelToken* cancel = nullptr);

// ---------------- KIT Export (EX-01, EX-04, EX-05) ----------------
struct KitExportItem {
    std::string candidateId;
    bool attack = true;
    core::Frame impactFrame = 0;
    int leadFrames = 0;
    drum::Channels pcm;
    int sampleRate = 48000;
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
