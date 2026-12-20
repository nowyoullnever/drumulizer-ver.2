// Focused SOUND-P4 §6 minimal smoke check:
// Non-musical fixture with distinct valid Bodies + fixed pattern with >=4 hits for the same role.
// Verifies:
//   1. Variety = 0.0 -> uses ONLY Primary take (0 extra prepared takes).
//   2. Variety = 0.50 -> uses BOTH Primary AND a different Body (RelatedBody), keeping ordinal 0 Primary.
//   3. Re-rendering the same result keeps the EXACT same takeId sequence and PCM.
#include "app_service.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <numbers>
#include <random>
#include <stdexcept>
#include <unordered_set>

namespace {
using namespace d2;
constexpr double pi = std::numbers::pi;
constexpr int kFs = 48000;

void req(bool ok, const char* msg) {
    if (!ok) throw std::runtime_error(msg);
}

void addLowThump(drum::Signal& sig, int pos, double f0, double f1, double decaySec, double clickGain) {
    const int len = static_cast<int>(kFs * 0.24);
    double phase = 0.0;
    for (int i = 0; i < len && pos + i < static_cast<int>(sig.size()); ++i) {
        const double t = static_cast<double>(i) / kFs;
        const double freq = f1 + (f0 - f1) * std::exp(-t / 0.018);
        phase += 2.0 * pi * freq / kFs;
        const double body = 0.72 * std::exp(-t / decaySec) * std::sin(phase);
        const double click = clickGain * std::exp(-t / 0.003) * std::sin(2.0 * pi * 680.0 * t);
        sig[static_cast<std::size_t>(pos + i)] =
            std::clamp(sig[static_cast<std::size_t>(pos + i)] + body + click, -0.95, 0.95);
    }
}

void addBandBurst(drum::Signal& sig, int pos, double fCenter, double decaySec, double amp, std::mt19937& rng) {
    std::uniform_real_distribution<double> uni(-1.0, 1.0);
    const int len = static_cast<int>(kFs * 0.14);
    for (int i = 0; i < len && pos + i < static_cast<int>(sig.size()); ++i) {
        const double t = static_cast<double>(i) / kFs;
        const double env = amp * std::exp(-t / decaySec);
        const double val = env * (0.65 * std::sin(2.0 * pi * fCenter * t) + 0.35 * uni(rng));
        sig[static_cast<std::size_t>(pos + i)] =
            std::clamp(sig[static_cast<std::size_t>(pos + i)] + val, -0.95, 0.95);
    }
}
} // namespace

int main() {
    // 4.0s non-musical fixture with 4 distinct low thumps (slightly varied pitch/decay/click)
    // plus mid/high bursts so all 4 roles have valid material.
    drum::Signal sig(kFs * 4, 0.0);
    std::mt19937 rng(2026);

    addLowThump(sig, static_cast<int>(kFs * 0.25), 118.0, 56.0, 0.085, 0.22);
    addLowThump(sig, static_cast<int>(kFs * 0.95), 132.0, 63.0, 0.072, 0.30);
    addLowThump(sig, static_cast<int>(kFs * 1.65), 108.0, 52.0, 0.095, 0.16);
    addLowThump(sig, static_cast<int>(kFs * 2.35), 144.0, 68.0, 0.068, 0.26);

    addBandBurst(sig, static_cast<int>(kFs * 0.60), 1150.0, 0.045, 0.55, rng);
    addBandBurst(sig, static_cast<int>(kFs * 1.30), 1450.0, 0.052, 0.50, rng);
    addBandBurst(sig, static_cast<int>(kFs * 2.00), 6200.0, 0.028, 0.45, rng);
    addBandBurst(sig, static_cast<int>(kFs * 2.75), 7400.0, 0.032, 0.42, rng);
    addBandBurst(sig, static_cast<int>(kFs * 3.30), 3200.0, 0.070, 0.38, rng);

    io::MemorySourceReader reader({sig, sig}, kFs, core::Role::Source);
    app::PreparationService prep;
    const auto idx = prep.scan(reader, {12, 55.0, analysis::SelectionVersion::MultiV1});
    req(idx && idx->candidates.size() >= 4, "Fixture produces >= 4 candidates");

    // Fixed 1-bar pattern with 4 Kick hits per bar -> 8 Kick hits across 2 bars!
    rhythm::RhythmPattern pat;
    pat.id = "smoke_p4_fixed";
    pat.name = "Smoke P4 Fixed";
    pat.supportedBars = {1, 2, 4, 8};
    pat.events = {
        {0, 0.0, rhythm::SlotRole::Kick, 0.92},
        {0, 1.0, rhythm::SlotRole::Kick, 0.55},
        {0, 2.0, rhythm::SlotRole::Kick, 0.84},
        {0, 3.0, rhythm::SlotRole::Kick, 0.48},
        {0, 1.0, rhythm::SlotRole::Snare, 0.85},
        {0, 3.0, rhythm::SlotRole::Snare, 0.78},
        {0, 0.5, rhythm::SlotRole::Hat, 0.65},
        {0, 1.5, rhythm::SlotRole::Hat, 0.45},
        {0, 2.5, rhythm::SlotRole::Hat, 0.72},
        {0, 3.5, rhythm::SlotRole::Hat, 0.50},
    };
    pat.timingHash = "smoke_p4_hash";

    rendering::MacroSettings macros;
    const int bpmMilli = 120000;
    const int bars = 2;
    const std::uint64_t seed = 42;

    // 1. Variety = 0.0 -> ONLY Primary take, 0 extra shots prepared!
    auto kit0 = app::buildActiveKit(reader, *idx, macros, seed, 0, nullptr, false, {}, {}, nullptr,
                                    &prep, rendering::AssemblyVersion::LayersV1, {}, {},
                                    rendering::ShapeVersion::ShapeV1);
    app::prepareLoopTakes(reader, *idx, kit0, pat, bpmMilli, bars, macros, seed, 0.0,
                          rendering::VariationVersion::TakesV1, rendering::AssemblyVersion::LayersV1,
                          rendering::ShapeVersion::ShapeV1, &prep);
    for (const auto& sl : kit0.slots) {
        req(sl.takes.size() == 1, "Variety=0 prepares zero extra takes");
    }
    const auto loop0 = app::renderDrumulizeLoop(kit0, pat, "smoke", bpmMilli, bars, seed, 1, 0,
                                                macros, nullptr, 0.0,
                                                rendering::VariationVersion::TakesV1);
    req(loop0.ok, "Variety=0 loop rendered");
    int kickHits0 = 0;
    for (const auto& hc : loop0.hitChoices) {
        if (hc.role == rhythm::SlotRole::Kick) {
            ++kickHits0;
            req(hc.takeId == "kick_01", "Variety=0 uses ONLY Primary kick_01");
            req(std::abs(hc.toneAmount) < 1e-12, "Variety=0 keeps toneAmount == 0");
        }
    }
    req(kickHits0 == 8, "Expected 8 Kick hits across 2 bars");

    // 2. Variety = 0.50 -> uses BOTH Primary AND a different Body (RelatedBody), ordinal 0 stays Primary!
    auto kit50 = app::buildActiveKit(reader, *idx, macros, seed, 0, nullptr, false, {}, {}, nullptr,
                                     &prep, rendering::AssemblyVersion::LayersV1, {}, {},
                                     rendering::ShapeVersion::ShapeV1);
    app::prepareLoopTakes(reader, *idx, kit50, pat, bpmMilli, bars, macros, seed, 0.50,
                          rendering::VariationVersion::TakesV1, rendering::AssemblyVersion::LayersV1,
                          rendering::ShapeVersion::ShapeV1, &prep);
    const auto loop50A = app::renderDrumulizeLoop(kit50, pat, "smoke", bpmMilli, bars, seed, 1, 0,
                                                  macros, nullptr, 0.50,
                                                  rendering::VariationVersion::TakesV1);
    req(loop50A.ok, "Variety=0.50 loop rendered");

    const auto& kickSlot = loop50A.kit.slots[0];
    const std::string primaryBodyId = kickSlot.plan.bodyId;
    bool usedPrimary = false;
    bool usedDifferentBody = false;
    std::vector<std::string> seqA;
    for (const auto& hc : loop50A.hitChoices) {
        if (hc.role != rhythm::SlotRole::Kick) continue;
        seqA.push_back(hc.takeId);
        if (hc.roleOrdinal == 0) {
            req(hc.takeId == "kick_01", "First audible hit must stay Primary");
        }
        for (const auto& t : kickSlot.takes) {
            if (t.id == hc.takeId) {
                if (t.kind == app::TakeKind::Primary) usedPrimary = true;
                if (t.kind == app::TakeKind::RelatedBody && t.plan.bodyId != primaryBodyId) {
                    usedDifferentBody = true;
                }
                break;
            }
        }
    }
    req(usedPrimary, "Variety=0.50 uses Primary kick take");
    req(usedDifferentBody, "Variety=0.50 uses a different Body (RelatedBody) take");

    // 3. Replay / re-render determinism -> exact same takeId sequence and bit-identical PCM!
    const auto loop50B = app::renderDrumulizeLoop(kit50, pat, "smoke", bpmMilli, bars, seed, 1, 0,
                                                  macros, nullptr, 0.50,
                                                  rendering::VariationVersion::TakesV1);
    req(loop50B.ok, "Second Variety=0.50 render succeeded");
    std::vector<std::string> seqB;
    for (const auto& hc : loop50B.hitChoices) {
        if (hc.role == rhythm::SlotRole::Kick) seqB.push_back(hc.takeId);
    }
    req(seqA == seqB, "Re-rendering preserves exact takeId sequence");
    req(loop50A.loopPcm == loop50B.loopPcm, "Re-rendering preserves bit-identical loop PCM");

    std::cout << "SOUND-P4 smoke PASS (kick takes=" << kickSlot.takes.size()
              << ", kick seq=";
    for (std::size_t i = 0; i < seqA.size(); ++i) {
        std::cout << (i ? "," : "") << seqA[i];
    }
    std::cout << ")\n";
    return 0;
}
