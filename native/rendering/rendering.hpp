#pragma once

#include "analysis.hpp"
#include "core.hpp"
#include "wav.hpp"

#include <array>
#include <filesystem>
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
};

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
    core::Frame impactFrame = 0;
    int localHit = 0;
    std::vector<drum::Parts> parts; // immutable STN decomposition from SOURCE only
    analysis::TimbreFeatures timbre;
    std::array<double, 24> descriptor24{};
    bool hasDescriptor24 = false;
    bool silent = false;
};

struct ResynthEventReport {
    core::Frame targetOnsetFrame = 0;
    std::string chosenCandidateId;
    double matchError = 0.0;
    double appliedStrength = 0.0;
    std::array<double, 4> targetBandDecayMs{};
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
                          const MacroSettings& settings = {});

} // namespace d2::rendering
