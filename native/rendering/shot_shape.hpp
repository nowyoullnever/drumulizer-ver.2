#pragma once

#include "rendering.hpp"

#include <atomic>
#include <string>
#include <string_view>

namespace d2::rendering {

inline constexpr std::string_view kShapeOff = "off-v0";
inline constexpr std::string_view kShapeV1 = "shape-v1";

inline constexpr std::string_view kShapeV2 = "shape-v2";

enum class ShapeVersion { OffV0, ShapeV1, ShapeV2 };

inline std::string_view shapeVersionString(ShapeVersion v) noexcept {
    if (v == ShapeVersion::ShapeV2) return kShapeV2;
    return (v == ShapeVersion::OffV0) ? kShapeOff : kShapeV1;
}

inline ShapeVersion parseShapeVersion(std::string_view s) {
    if (s == kShapeOff) return ShapeVersion::OffV0;
    if (s == kShapeV2) return ShapeVersion::ShapeV2;
    if (s == kShapeV1) return ShapeVersion::ShapeV1;
    throw core::EngineError(core::ErrorCode::InputInvalid,
                            "Unsupported shapeVersion: " + std::string(s));
}

// Neutral P3 bypass condition: XY == (0,0) and Character == 0.5 (SOUND-P3 §1).
inline bool isNeutralShape(const MacroSettings& s) noexcept {
    return std::abs(s.materialX) <= 1e-9 && std::abs(s.materialY) <= 1e-9 &&
           std::abs(s.character - 0.5) <= 1e-6;
}

inline bool isNeutralShape(const MacroSettings& s, ShapeVersion version) noexcept {
    return isNeutralShape(s) && (version != ShapeVersion::ShapeV2 ||
        (std::abs(s.punch - 0.60) <= 1e-9 && std::abs(s.identity - 0.55) <= 1e-9));
}

// Internal P2 shot preparation macro copy: neutral XY=(0,0), Character=0.5, preserving
// Identity / Punch / Decay / Dirt so legacy Material/Character paths don't double-apply with P3!
inline MacroSettings neutralShapeMacros(const MacroSettings& s) noexcept {
    MacroSettings out = s;
    out.character = 0.5;
    out.materialX = 0.0;
    out.materialY = 0.0;
    return out;
}

struct ShapeInputContext {
    int roleIndex = 0; // 0=Kick, 1=Snare, 2=Hat, 3=Texture
    ShapeVersion version = ShapeVersion::ShapeV1;
    const analysis::SourceFeatures* bodyFeatures = nullptr;
    int validObsFrames = 0; // real non-zero-padded frames after leadFrames (0 => lengthFrames - leadFrames)
};

// Apply SOUND-P3.2 (attack protection + source-driven low body) & P3.3 (32-ERB time-frequency map)
// ONCE to a single or P2-assembled PreparedShot, returning an immutable shaped PreparedShot.
PreparedShot applyShotShape(const PreparedShot& inputShot, const MacroSettings& userSettings,
                            const ShapeInputContext& ctx, core::CancelToken* cancel = nullptr,
                            std::atomic<size_t>* measurementCalls = nullptr);

} // namespace d2::rendering
