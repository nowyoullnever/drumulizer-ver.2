// Focused SOUND-P5 §6 minimal smoke check:
// Non-musical SOURCE with:
//   1. Mid-range hit lacking high frequencies (at 0.25s)
//   2. Sustained tone with a different mid spectral envelope (at 1.05s)
//   3. High-frequency friction segments (at 1.95s & 2.75s)
// Evaluates the SAME ShotPlan through PreparationService::prepareAssembled:
//   - Imprint = 0 -> bit-exact identical to baseline shot.
//   - Imprint > 0 -> preserves lengthFrames, leadFrames, and first 5ms PCM bit-exact,
//                    changes mid-range spectral envelope, and reduces valid high-band deficit!
#include "app_service.hpp"
#include "erb_stft.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <numbers>
#include <random>
#include <stdexcept>

namespace {
using namespace d2;
constexpr double pi = std::numbers::pi;
constexpr int kFs = 48000;

void req(bool ok, const char* msg) {
    if (!ok) throw std::runtime_error(msg);
}

// Compute mean normalized ERB profile over 300 Hz .. 3000 Hz after leadFrames + 10ms.
std::array<double, 32> midErbProfile(const drum::Channels& pcm, int fs, int lead) {
    const auto stft = rendering::detail::forwardStft(pcm, rendering::detail::kStftSize);
    const auto& erbMap = rendering::detail::cachedErbMap(fs);
    const auto eMap = rendering::detail::computeErbEnergyMap(stft, erbMap);
    std::array<double, 32> acc{};
    double sum = 0.0;
    for (int f = 0; f < stft.numFrames; ++f) {
        const double center = static_cast<double>(f * rendering::detail::kStftHop - stft.pad +
                                                  rendering::detail::kStftSize / 2);
        const double ms = 1000.0 * (center - static_cast<double>(lead)) / static_cast<double>(fs);
        if (ms < 10.0 || center >= static_cast<double>(stft.outLen)) continue;
        for (int b = 0; b < 32; ++b) {
            const double hz = erbMap.bandCenterHz[static_cast<std::size_t>(b)];
            if (hz < 300.0 || hz > 3000.0) continue;
            acc[static_cast<std::size_t>(b)] += eMap[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)];
            sum += eMap[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)];
        }
    }
    if (sum > 1e-18) {
        for (double& v : acc) v /= sum;
    }
    return acc;
}

double highBandEnergy(const drum::Channels& pcm, int fs, int lead) {
    const auto stft = rendering::detail::forwardStft(pcm, rendering::detail::kStftSize);
    const auto& erbMap = rendering::detail::cachedErbMap(fs);
    const auto eMap = rendering::detail::computeErbEnergyMap(stft, erbMap);
    double e = 0.0;
    for (int f = 0; f < stft.numFrames; ++f) {
        const double center = static_cast<double>(f * rendering::detail::kStftHop - stft.pad +
                                                  rendering::detail::kStftSize / 2);
        const double ms = 1000.0 * (center - static_cast<double>(lead)) / static_cast<double>(fs);
        if (ms < 10.0 || center >= static_cast<double>(stft.outLen)) continue;
        for (int b = 0; b < 32; ++b) {
            if (erbMap.bandCenterHz[static_cast<std::size_t>(b)] >= 3500.0) {
                e += eMap[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)];
            }
        }
    }
    return e;
}
} // namespace

int main() try {
    drum::Signal sig(kFs * 7 / 2, 0.0); // 3.5s
    std::mt19937 rng(2026);
    std::uniform_real_distribution<double> uni(-1.0, 1.0);

    // 1. Mid-range hit at 0.25s: strong 450Hz + 780Hz + 1500Hz, NO high frequencies (>3.5kHz)
    const int hitPos = kFs / 4;
    for (int i = 0; i < static_cast<int>(kFs * 0.22); ++i) {
        const double t = static_cast<double>(i) / kFs;
        const double v = 0.48 * std::exp(-t / 0.055) * std::sin(2.0 * pi * 450.0 * t) +
                         0.32 * std::exp(-t / 0.045) * std::sin(2.0 * pi * 780.0 * t) +
                         0.16 * std::exp(-t / 0.035) * std::sin(2.0 * pi * 1550.0 * t);
        sig[static_cast<std::size_t>(hitPos + i)] = std::clamp(v, -0.92, 0.92);
    }

    // 2. Sustained sound with distinct mid vowel-like formants (1.95kHz + 2.75kHz) + light high shimmer at 1.05s
    const int susPos = static_cast<int>(kFs * 1.05);
    double lpS = 0.0;
    const double aHi = 1.0 - std::exp(-2.0 * pi * 4200.0 / kFs);
    for (int i = 0; i < static_cast<int>(kFs * 0.28); ++i) {
        const double t = static_cast<double>(i) / kFs;
        const double env = std::sin(pi * std::min(1.0, t / 0.28));
        const double nx = uni(rng);
        lpS += aHi * (nx - lpS);
        const double hi = nx - lpS;
        const double v = env * (0.42 * std::sin(2.0 * pi * 1950.0 * t) +
                                0.30 * std::sin(2.0 * pi * 2750.0 * t) + 0.14 * hi);
        sig[static_cast<std::size_t>(susPos + i)] = std::clamp(v, -0.92, 0.92);
    }

    // 3. High-frequency friction burst at 1.95s (rich 4.5..12 kHz + mid support so snare affinity stays high)
    const int fricPos = static_cast<int>(kFs * 1.95);
    double lpF1 = 0.0;
    for (int i = 0; i < static_cast<int>(kFs * 0.24); ++i) {
        const double t = static_cast<double>(i) / kFs;
        const double env = 0.85 * std::exp(-t / 0.090) * std::min(1.0, t / 0.008);
        const double nx = uni(rng);
        lpF1 += aHi * (nx - lpF1);
        const double hi = nx - lpF1;
        const double v = env * (0.55 * hi + 0.24 * std::sin(2.0 * pi * 1100.0 * t));
        sig[static_cast<std::size_t>(fricPos + i)] = std::clamp(v, -0.92, 0.92);
    }

    // 4. Second mid+high burst at 2.75s so RoleGapGoal and CommonKitEnvelope both have >= 3 distinct regions
    const int fricPos2 = static_cast<int>(kFs * 2.75);
    double lpF2 = 0.0;
    for (int i = 0; i < static_cast<int>(kFs * 0.24); ++i) {
        const double t = static_cast<double>(i) / kFs;
        const double env = 0.80 * std::exp(-t / 0.085) * std::min(1.0, t / 0.006);
        const double nx = uni(rng);
        lpF2 += aHi * (nx - lpF2);
        const double hi = nx - lpF2;
        const double v = env * (0.50 * hi + 0.28 * std::sin(2.0 * pi * 1350.0 * t) +
                                0.18 * std::sin(2.0 * pi * 2300.0 * t));
        sig[static_cast<std::size_t>(fricPos2 + i)] = std::clamp(v, -0.92, 0.92);
    }

    io::MemorySourceReader reader({sig, sig}, kFs, core::Role::Source);
    app::PreparationService prep;
    const auto idx = prep.scan(reader, {12, 55.0, analysis::SelectionVersion::MultiV1});
    req(idx && idx->candidates.size() >= 3, "Fixture yields >= 3 candidates");

    // Pick candidate closest to the mid-range hit at 0.25s (lacking highs)
    const analysis::CandidateEntry* midCand = &idx->candidates.front();
    core::Frame bestD = std::llabs(midCand->impactFrame - hitPos);
    for (const auto& c : idx->candidates) {
        const core::Frame d = std::llabs(c.impactFrame - hitPos);
        if (d < bestD) {
            bestD = d;
            midCand = &c;
        }
    }

    // Build fixed single-v0 ShotPlan for this mid-range hit (role=1 Snare)
    rendering::ShotPlan plan;
    plan.bodyId = midCand->id;
    plan.assemblyVersion = std::string(rendering::kAssemblySingle);
    plan.roleIndex = 1;
    plan.planId = rendering::computePlanId(idx->contentFingerprint, idx->firstSourceFrame,
                                           idx->endSourceFrame, idx->engineHz, plan);

    rendering::MacroSettings macros; // Neutral P3 macros (XY=(0,0), Char=0.5) -> verifies P5 works even at P3 center!

    const auto shotOff = prep.prepareAssembled(
        reader, *idx, plan, macros, nullptr, 0, {}, rendering::ShapeVersion::ShapeV1,
        {rendering::ImprintVersion::OffV0, 0.0});
    const auto shotZero = prep.prepareAssembled(
        reader, *idx, plan, macros, nullptr, 0, {}, rendering::ShapeVersion::ShapeV1,
        {rendering::ImprintVersion::ImprintV1, 0.0});
    req(shotOff && shotZero, "Baseline and Imprint=0 shots rendered");
    req(shotOff->pcm == shotZero->pcm, "Imprint=0 is bit-exact identical to baseline shot");

    const auto shotImp = prep.prepareAssembled(
        reader, *idx, plan, macros, nullptr, 0, {}, rendering::ShapeVersion::ShapeV1,
        {rendering::ImprintVersion::ImprintV1, 0.85});
    req(shotImp != nullptr, "Imprint=0.85 shot rendered");
    req(shotImp->lengthFrames == shotOff->lengthFrames, "Total lengthFrames strictly preserved");
    req(shotImp->leadFrames == shotOff->leadFrames, "leadFrames strictly preserved");

    // Verify pre-roll + first 5ms after leadFrames are BIT-EXACT identical!
    const int protectEnd = std::min(shotOff->lengthFrames,
                                    shotOff->leadFrames + static_cast<int>(std::floor(0.005 * kFs)));
    double maxProtDiff = 0.0;
    for (std::size_t c = 0; c < shotOff->pcm.size(); ++c) {
        for (int i = 0; i < protectEnd; ++i) {
            maxProtDiff = std::max(maxProtDiff,
                                   std::abs(shotImp->pcm[c][static_cast<std::size_t>(i)] -
                                            shotOff->pcm[c][static_cast<std::size_t>(i)]));
        }
    }
    req(maxProtDiff == 0.0, "Pre-roll and first 5ms must be strictly bit-exact unchanged");

    const auto profOff = midErbProfile(shotOff->pcm, kFs, shotOff->leadFrames);
    const auto profImp = midErbProfile(shotImp->pcm, kFs, shotImp->leadFrames);
    double midL1 = 0.0;
    for (std::size_t b = 0; b < 32; ++b) midL1 += std::abs(profImp[b] - profOff[b]);
    const double hiBefore = highBandEnergy(shotOff->pcm, kFs, shotOff->leadFrames);
    const double hiAfter = highBandEnergy(shotImp->pcm, kFs, shotImp->leadFrames);

    std::cout << "P5 diag: envApplied=" << shotImp->imprintReport.envelopeApplied
              << " fillApplied=" << shotImp->imprintReport.fillApplied
              << " midL1=" << midL1
              << " hiBefore=" << hiBefore << " hiAfter=" << hiAfter
              << " defBefore=" << shotImp->imprintReport.deficitBefore
              << " defAfter=" << shotImp->imprintReport.deficitAfter
              << " omit=" << shotImp->imprintReport.omittedReason
              << " cands=" << idx->candidates.size() << "\n";

    req(shotImp->imprintReport.envelopeApplied, "P5.2 envelope transfer applied");
    req(midL1 > 0.015, "Mid-range spectral envelope measurably shifted");
    req(shotImp->imprintReport.fillApplied, "P5.3 selective gap fill applied");
    req(shotImp->imprintReport.deficitAfter < shotImp->imprintReport.deficitBefore,
        "Measured deficit strictly reduced after gap fill");
    req(hiAfter > hiBefore * 1.25, "High-band (>3.5kHz) energy increased cleanly from SOURCE friction");

    std::cout << "SOUND-P5 smoke PASS (midL1=" << midL1
              << ", hiRatio=" << (hiAfter / std::max(1e-12, hiBefore))
              << ", defBefore=" << shotImp->imprintReport.deficitBefore
              << ", defAfter=" << shotImp->imprintReport.deficitAfter
              << ", filledBands=" << shotImp->imprintReport.filledErbBands.size() << ")\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << "SOUND-P5 smoke FAIL: " << e.what() << "\n";
    return 1;
}
