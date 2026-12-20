#pragma once

#include "dsp.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace d2::core {

inline constexpr int kSchemaVersion = 1;
inline constexpr std::string_view kEngineRevision = "d2-engine-sound-p0";
inline constexpr std::string_view kAnalysisVersion = "stn-ref-v1";
inline constexpr std::string_view kResamplerVersion = "sinc-kaiser-v1";
inline constexpr std::string_view kRenderVersion = "abcd-material-v1";

using Frame = std::int64_t;

enum class Role { Source, Target };

enum class Mode { Drumulize, Resynth };

enum class RangeDecision { Ready, SelectRange, TooShort, Invalid };

enum class ErrorCode {
    Ok,
    InputInvalid,
    UnsupportedFormat,
    RangeRequired,
    TooShort,
    ReadShort,
    SourceChanged,
    InvalidPcm,
    PeakOverRange,
    Silent,
    NoCandidate,
    LimitedMaterial,
    PartialResult,
    TargetMissing,
    TargetSilent,
    TargetNoEvents,
    CatalogMissing,
    CatalogInvalid,
    NoAlternative,
    FidelityInvalid,
    TimingInvalid,
    DeviceLost,
    ExportIo,
    DiskFull,
    Cancelled,
    StaleResult,
    NotFound,
};

std::string_view errorCodeString(ErrorCode code) noexcept;

class EngineError : public std::runtime_error {
public:
    EngineError(ErrorCode code, std::string message)
        : std::runtime_error(std::move(message)), code_(code) {}
    ErrorCode code() const noexcept { return code_; }

private:
    ErrorCode code_;
};

// Exact integer frame bounds check (IN-02).
RangeDecision decideRange(Role role, Frame fs, Frame total, Frame first, Frame end) noexcept;

// Internal sample rate selection (IN-04): preserve 44.1/48 kHz, resample others to 48 kHz.
constexpr int selectInternalRate(int sourceRate) noexcept {
    return (sourceRate == 44100 || sourceRate == 48000) ? sourceRate : 48000;
}

// Exact integer frame mapping without per-block rounding drift (IN-04).
Frame mapSourceToInternalFrame(Frame sourceFrame, Frame selectionFirst, int sourceRate,
                               int internalRate) noexcept;

// Material XY weights (MX-05): x right, y down.
// Order: [0]=Auto, [1]=Mechanical, [2]=Digital, [3]=Degraded, [4]=Alien.
std::array<double, 5> materialWeights(double x, double y);

// Monotonic session revision stamp (SS-01..03).
struct Stamp {
    std::uint64_t source = 0;
    std::uint64_t target = 0;
    std::uint64_t controls = 0;
    std::uint64_t selection = 0;
    bool operator==(const Stamp&) const = default;
};

inline bool acceptResult(const Stamp& current, const Stamp& done, bool usesTarget,
                         bool usesSelection = false) noexcept {
    if (current.source != done.source || current.controls != done.controls) return false;
    if (usesTarget && current.target != done.target) return false;
    if (usesSelection && current.selection != done.selection) return false;
    return true;
}

// Product-level request stamp separating mode, kit, rhythm, and monotonic serial (SES-02).
struct RequestStamp {
    Mode mode = Mode::Drumulize;
    std::uint64_t source = 0;
    std::uint64_t target = 0;
    std::uint64_t kit = 0;
    std::uint64_t rhythm = 0;
    std::uint64_t controls = 0;
    std::uint64_t format = 0;
    std::uint64_t serial = 0;
    bool operator==(const RequestStamp&) const = default;
};

inline bool publishable(const RequestStamp& current, const RequestStamp& done) noexcept {
    if (current.mode != done.mode || current.serial != done.serial ||
        current.source != done.source || current.kit != done.kit ||
        current.controls != done.controls || current.format != done.format) {
        return false;
    }
    return (current.mode == Mode::Drumulize) ? (current.rhythm == done.rhythm)
                                             : (current.target == done.target);
}

class CancelToken {
public:
    void cancel() noexcept { cancelled_.store(true, std::memory_order_release); }
    bool isCancelled() const noexcept { return cancelled_.load(std::memory_order_acquire); }
    void throwIfCancelled() const {
        if (isCancelled()) throw EngineError(ErrorCode::Cancelled, "Operation cancelled");
    }

private:
    std::atomic<bool> cancelled_{false};
};

// Immutable cache key (SS-05). Never relies on path alone.
struct CacheKey {
    std::string contentFingerprint;
    Role role = Role::Source;
    Frame firstFrame = 0;
    Frame endFrame = 0;
    int sourceHz = 48000;
    int engineHz = 48000;
    int channels = 1;
    std::string resamplerVersion{kResamplerVersion};
    std::string analysisVersion{kAnalysisVersion};
    std::string candidateId;
    bool operator==(const CacheKey&) const = default;
    std::string toString() const;
};

// ReferenceAdapter (AR-01): read-only bridge into the preserved drum_lab C++20 double core.
namespace ref {

inline std::vector<drum::Parts> split(const drum::Channels& pcm, int fs) {
    return drum::split(pcm, fs);
}

inline std::vector<drum::Candidate> shortlist(std::span<const drum::Probe> probes,
                                              int regions = 12) {
    return drum::shortlist(probes, regions);
}

inline int refine(drum::View left, drum::View right, const drum::Probe& bin) {
    return drum::refine(left, right, bin);
}

inline drum::Channels preview(const std::vector<drum::Parts>& parts, int fs, int onset, int length,
                              drum::Settings p) {
    return drum::preview(parts, fs, onset, length, p);
}

inline std::array<double, 24> describe(const drum::Parts& parts, int fs, int onset) {
    return drum::describe(parts, fs, onset);
}

inline drum::Match closest(std::span<const std::array<double, 24>> pool,
                           const std::array<double, 24>& query) {
    return drum::closest(pool, query);
}

} // namespace ref

} // namespace d2::core
