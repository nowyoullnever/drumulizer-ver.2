#pragma once

#include "core.hpp"
#include "wav.hpp"

#include <array>
#include <string>
#include <vector>

namespace d2::analysis {

struct TimbreFeatures {
    std::array<double, 4> bandEnergy{}; // sub/low, low-mid, high-mid, high (normalized sum=1)
    double spectralCentroidHz = 0.0;
    double spectralFlatness = 0.0;
};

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
    core::Frame impactFrame = 0; // range-relative absolute frame
    double score = 0.0;
    TimbreFeatures timbre;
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
    core::Frame decodedOrigin = 0;
};

struct IndexOptions {
    int regions = 12;
    double sensitivity = 50.0; // 0..100 (MX-07). 50 matches reference thresholds.
};

// Deterministic candidate ID (PR-05). Never random, never depends on path.
std::string makeCandidateId(const std::string& fingerprint, core::Frame firstSourceFrame,
                            core::Frame endSourceFrame, core::Frame binStartFrame, bool attack,
                            std::string_view analysisVersion = core::kAnalysisVersion);

// First-pass full scan using preserved drum::Scan (AN-01..06).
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
TargetEvent measureEvent(const drum::Channels &pcm, int fs, int onset, int length);
TargetEvent limitObservation(const TargetEvent &event, double durationMs);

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
