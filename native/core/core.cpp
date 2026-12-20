#include "core.hpp"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace d2::core {

std::string_view errorCodeString(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::Ok: return "OK";
    case ErrorCode::InputInvalid: return "INPUT_INVALID";
    case ErrorCode::UnsupportedFormat: return "UNSUPPORTED_FORMAT";
    case ErrorCode::RangeRequired: return "RANGE_REQUIRED";
    case ErrorCode::TooShort: return "TOO_SHORT";
    case ErrorCode::ReadShort: return "READ_SHORT";
    case ErrorCode::SourceChanged: return "SOURCE_CHANGED";
    case ErrorCode::InvalidPcm: return "INVALID_PCM";
    case ErrorCode::PeakOverRange: return "PEAK_OVER_RANGE";
    case ErrorCode::Silent: return "SILENT";
    case ErrorCode::NoCandidate: return "NO_CANDIDATE";
    case ErrorCode::LimitedMaterial: return "LIMITED_MATERIAL";
    case ErrorCode::PartialResult: return "PARTIAL_RESULT";
    case ErrorCode::TargetMissing: return "TARGET_MISSING";
    case ErrorCode::TargetSilent: return "TARGET_SILENT";
    case ErrorCode::TargetNoEvents: return "TARGET_NO_EVENTS";
    case ErrorCode::CatalogMissing: return "CATALOG_MISSING";
    case ErrorCode::CatalogInvalid: return "CATALOG_INVALID";
    case ErrorCode::NoAlternative: return "NO_ALTERNATIVE";
    case ErrorCode::FidelityInvalid: return "FIDELITY_INVALID";
    case ErrorCode::TimingInvalid: return "TIMING_INVALID";
    case ErrorCode::DeviceLost: return "DEVICE_LOST";
    case ErrorCode::ExportIo: return "EXPORT_IO";
    case ErrorCode::DiskFull: return "DISK_FULL";
    case ErrorCode::Cancelled: return "CANCELLED";
    case ErrorCode::StaleResult: return "STALE_RESULT";
    case ErrorCode::NotFound: return "NOT_FOUND";
    }
    return "INPUT_INVALID";
}

RangeDecision decideRange(Role role, Frame fs, Frame total, Frame first, Frame end) noexcept {
    if (fs < 1 || fs > 768000 || first < 0 || first >= end || end > total) {
        return RangeDecision::Invalid;
    }
    const Frame n = end - first;
    const Frame minMs = (role == Role::Source) ? 50 : 100;
    const Frame minFrames = (fs * minMs + 999) / 1000;
    const Frame maxSeconds = (role == Role::Source) ? 600 : 180;
    if (n < minFrames) return RangeDecision::TooShort;
    if (n > fs * maxSeconds) return RangeDecision::SelectRange;
    return RangeDecision::Ready;
}

Frame mapSourceToInternalFrame(Frame sourceFrame, Frame selectionFirst, int sourceRate,
                               int internalRate) noexcept {
    if (sourceRate <= 0 || internalRate <= 0) return 0;
    const long double rel = static_cast<long double>(sourceFrame - selectionFirst);
    const long double scaled =
        rel * static_cast<long double>(internalRate) / static_cast<long double>(sourceRate);
    return static_cast<Frame>(std::llround(scaled));
}

std::array<double, 5> materialWeights(double x, double y) {
    if (!std::isfinite(x) || !std::isfinite(y)) {
        throw EngineError(ErrorCode::InputInvalid, "Material XY must be finite");
    }
    x = std::clamp(x, -1.0, 1.0);
    y = std::clamp(y, -1.0, 1.0);
    const double r = std::max(std::abs(x), std::abs(y));
    if (r == 0.0) return {1.0, 0.0, 0.0, 0.0, 0.0};
    const double u = (1.0 + x / r) * 0.5;
    const double v = (1.0 + y / r) * 0.5;
    return {1.0 - r, r * (1.0 - u) * (1.0 - v), r * u * (1.0 - v), r * (1.0 - u) * v, r * u * v};
}

std::string CacheKey::toString() const {
    std::ostringstream os;
    os << contentFingerprint << "|" << (role == Role::Source ? "src" : "tgt") << "|" << firstFrame
       << ":" << endFrame << "|" << sourceHz << "->" << engineHz << "|" << channels << "ch|"
       << resamplerVersion << "|" << analysisVersion << "|" << candidateId;
    return os.str();
}

} // namespace d2::core
