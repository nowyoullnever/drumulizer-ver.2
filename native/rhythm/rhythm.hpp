#pragma once

#include "core.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace d2::rhythm {

enum class SlotRole { Kick = 0, Snare = 1, Hat = 2, Texture = 3 };

inline const char* slotRoleName(SlotRole r) noexcept {
    switch (r) {
    case SlotRole::Kick: return "kick";
    case SlotRole::Snare: return "snare";
    case SlotRole::Hat: return "hat";
    case SlotRole::Texture: return "texture";
    }
    return "texture";
}

inline int slotRoleMidiNote(SlotRole r) noexcept {
    switch (r) {
    case SlotRole::Kick: return 36;    // GM Bass Drum 1
    case SlotRole::Snare: return 38;   // GM Acoustic Snare
    case SlotRole::Hat: return 42;     // GM Closed Hi-Hat
    case SlotRole::Texture: return 39; // GM Hand Clap / Perc
    }
    return 39;
}

// Exact integer loop duration in frames (TIM-01).
// Throws EngineError(TimingInvalid) on invalid rate, BPM, or bar count.
core::Frame calculateLoopFrames(int sampleRate, int bpmMilli, int bars);

// Exact cross-rate TARGET duration scaling (RES-05).
core::Frame scaledTargetDuration(core::Frame targetFrames, int inputHz, int outputHz);

// Circular buffer destination frame keeping impact aligned at anchor (TIM-02).
core::Frame wrapDestinationFrame(core::Frame anchor, core::Frame offset, core::Frame lead,
                                 core::Frame loopFrames);

struct RhythmEvent {
    int bar = 0;            // 0-based inside pattern phrasing
    double beat = 0.0;      // 0.0 .. timeSigNum (4/4 -> [0, 4))
    SlotRole role = SlotRole::Kick;
    double velocity = 0.85; // 0..1
};

struct RhythmPattern {
    std::string id;
    std::string version;
    std::string name;
    int timeSigNum = 4;
    int timeSigDen = 4;
    std::vector<int> supportedBars;
    std::string sourceTitle;
    std::string sourceEdition;
    std::string sourcePage;
    std::string conversionNote;
    bool distributionApproved = false;
    std::vector<RhythmEvent> events;
    std::string timingHash; // SHA-256 of canonical timing events (independent of name/id)
};

// Expand a pattern's phrasing cleanly across requested bar count into exact frame anchors.
struct PlacedBeatEvent {
    core::Frame anchorFrame = 0;
    SlotRole role = SlotRole::Kick;
    double velocity = 0.85;
    int bar = 0;
    double beat = 0.0;
};

std::vector<PlacedBeatEvent> expandPatternEvents(const RhythmPattern& pattern, int sampleRate,
                                                 int bpmMilli, int bars);

// Compute canonical timing-only SHA-256 hash so identical patterns under different names deduplicate.
std::string computeTimingHash(const RhythmPattern& pattern);

class RhythmCatalog {
public:
    // Load and validate a rhythm_bank.json catalog file (throws CatalogMissing / CatalogInvalid).
    static RhythmCatalog loadFromFile(const std::filesystem::path& path);
    // Load and validate from raw JSON string (used for tests and embedded fallback checks).
    static RhythmCatalog loadFromJson(const std::string& jsonText);

    // Search standard locations relative to executable directory / CWD.
    static std::filesystem::path findDefaultBankPath(const std::filesystem::path& exeDir = {});

    // Append a user-owned custom JSON rhythm pattern (CAT-01).
    void addUserPatternFromFile(const std::filesystem::path& path);

    const std::string& version() const noexcept { return catalogVersion_; }
    const std::vector<RhythmPattern>& patterns() const noexcept { return patterns_; }

    std::vector<const RhythmPattern*> candidatesForBars(int bars) const;
    const RhythmPattern* findById(const std::string& id) const;

    // Deterministic pattern selection using SplitMix64 (independent of clock/locale/file order).
    // When multiple unique timing hashes exist for `bars`, avoids `excludeTimingHash` if non-empty.
    const RhythmPattern& selectDeterministic(std::uint64_t seed, std::uint64_t revision, int bars,
                                             const std::string& excludeTimingHash = {}) const;

private:
    std::string catalogVersion_;
    std::vector<RhythmPattern> patterns_;
};

// Export verified timing events to a Standard MIDI File (SMF Format 0, PPQN=480) (EXP-04).
void exportMidiFile(const std::filesystem::path& path, const RhythmPattern& pattern, int bpmMilli,
                    int bars);

} // namespace d2::rhythm
