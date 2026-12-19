#pragma once
#include "Copy.hpp"
namespace d2::ui::v1 {
// Project these flags from a single current, committed result snapshot.
struct State {
    bool resynth{}, ready{}, busy{}, catalog{}, rhythmLocked{}, kitLocked{}, allSlotsLocked{};
};
struct Variation {
    bool rhythm{}, kit{};
    constexpr bool enabled() const { return rhythm || kit; }
    constexpr Key label() const {
        if (rhythm && kit) return Key::NewLoop;
        if (rhythm) return Key::NewRhythm;
        if (kit) return Key::NewKit;
        return Key::AllLocked;
    }
};
constexpr Variation variation(State s) {
    if (s.resynth || !s.ready || s.busy || !s.catalog) return {};
    return { !s.rhythmLocked, !s.kitLocked && !s.allSlotsLocked };
}
enum class Output { Loop, Kit, Stems, Midi, All, Resynth };
constexpr bool accepts(State s, Output out) {
    return s.ready && !s.busy && (s.resynth == (out == Output::Resynth));
}
enum class Drop { Reject, Source, Target };
constexpr Drop route(bool resynth, bool inSource, bool inTarget) {
    if (inSource && inTarget) return Drop::Reject;
    if (inTarget) return resynth ? Drop::Target : Drop::Reject;
    return inSource ? Drop::Source : Drop::Reject;
}
} // namespace d2::ui::v1
