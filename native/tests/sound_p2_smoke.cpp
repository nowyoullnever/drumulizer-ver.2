// Focused SOUND-P2 §6.2 smoke check:
// 1. Non-musical test input with distinct Body, Attack, and Texture/Tail alternatives.
// 2. Verify a single assembled shot receives real audible contributions from >= 2 distinct SOURCE segments.
// 3. Lock Body, run Replace Surface -> verify Body ID stays identical while planId & PCM change.
#include "app_service.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <numbers>
#include <random>
#include <stdexcept>
#include <vector>

namespace {
using namespace d2;
constexpr double pi = std::numbers::pi;
constexpr int kFs = 48000;

void req(bool ok, const char* msg) {
    if (!ok) throw std::runtime_error(msg);
}

drum::Signal makeNoise(int len, double loHz, double hiHz, double amp, std::uint32_t seed) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> uni(-1.0, 1.0);
    drum::Signal s(static_cast<std::size_t>(len), 0.0);
    const double aLo = 1.0 - std::exp(-2.0 * pi * loHz / kFs);
    const double aHi = 1.0 - std::exp(-2.0 * pi * hiHz / kFs);
    double l1 = 0.0, h1 = 0.0, sq = 0.0;
    for (int i = 0; i < len; ++i) {
        double x = uni(rng);
        l1 += aLo * (x - l1);
        x -= l1;
        h1 += aHi * (x - h1);
        s[static_cast<std::size_t>(i)] = h1;
        sq += h1 * h1;
    }
    const double rms = std::sqrt(sq / std::max(1, len));
    const double g = (rms > 1e-12) ? (amp / rms) : 0.0;
    for (double& v : s) v = std::clamp(v * g, -0.92, 0.92);
    return s;
}
} // namespace

int main() {
    // 6-second non-musical test fixture with clearly separated materials:
    // 0.2s: soft-onset warm 95Hz low body (slow 35ms ramp -> dull attack!)
    // 1.2s: sharp crisp broadband click #1 (5ms burst -> strong Attack candidate #1)
    // 2.2s: sharp crisp high-mid click #2 (6ms burst -> strong Attack candidate #2)
    // 3.1s: steady 4-11kHz friction hiss #1 (300ms -> strong Texture candidate #1)
    // 4.1s: steady 2.5-7kHz friction hiss #2 (300ms -> strong Texture candidate #2)
    // 5.1s: long 220ms decaying mid-low tail (strong Tail candidate)
    drum::Signal sig(kFs * 6, 0.0);

    // Dull-attack low Body at 0.2s
    for (int i = 0; i < kFs * 4 / 10; ++i) {
        const double t = double(i) / kFs;
        const double ramp = std::min(1.0, t / 0.035);
        sig[kFs / 5 + i] = 0.72 * ramp * std::exp(-t / 0.14) * std::sin(2.0 * pi * 95.0 * t);
    }
    // Sharp Attack #1 at 1.2s
    {
        auto nz = makeNoise(kFs / 40, 1200.0, 9000.0, 0.35, 11);
        for (int i = 0; i < kFs / 40; ++i) {
            const double t = double(i) / kFs;
            sig[kFs + kFs / 5 + i] = std::clamp((0.50 * std::sin(2.0 * pi * 1800.0 * t) + 0.50 * nz[i]) *
                                                    std::exp(-t / 0.004),
                                                -0.95, 0.95);
        }
    }
    // Sharp Attack #2 at 2.2s
    {
        auto nz = makeNoise(kFs / 40, 2200.0, 12000.0, 0.35, 22);
        for (int i = 0; i < kFs / 40; ++i) {
            const double t = double(i) / kFs;
            sig[kFs * 2 + kFs / 5 + i] = std::clamp((0.45 * std::sin(2.0 * pi * 3100.0 * t) + 0.55 * nz[i]) *
                                                        std::exp(-t / 0.005),
                                                    -0.95, 0.95);
        }
    }
    // Friction Texture #1 at 3.1s
    {
        auto nz = makeNoise(kFs * 3 / 10, 4000.0, 11000.0, 0.24, 33);
        for (int i = 0; i < kFs * 3 / 10; ++i) sig[kFs * 3 + kFs / 10 + i] = nz[i];
    }
    // Friction Texture #2 at 4.1s
    {
        auto nz = makeNoise(kFs * 3 / 10, 2200.0, 7500.0, 0.24, 44);
        for (int i = 0; i < kFs * 3 / 10; ++i) sig[kFs * 4 + kFs / 10 + i] = nz[i];
    }
    // Long decaying Tail at 5.1s
    for (int i = 0; i < kFs * 6 / 10; ++i) {
        const double t = double(i) / kFs;
        sig[kFs * 5 + kFs / 10 + i] = 0.65 * std::exp(-t / 0.17) * std::sin(2.0 * pi * 260.0 * t);
    }

    io::MemorySourceReader reader({sig, sig}, kFs, core::Role::Source);
    app::PreparationService prep;
    const auto idx = prep.scan(reader, {12, 50.0, analysis::SelectionVersion::MultiV1});
    req(idx && idx->candidates.size() >= 4, "Smoke fixture yields >= 4 distinct candidates");

    rendering::MacroSettings macros;
    auto kit = app::buildActiveKit(reader, *idx, macros, 42, 0, nullptr, false, {}, {}, nullptr, &prep,
                                   rendering::AssemblyVersion::LayersV1);

    // Find a filled slot with >= 2 distinct SOURCE segments contributing!
    int multiSlot = -1;
    for (int s = 0; s < app::kKitSlotCount; ++s) {
        const auto& sl = kit.slots[static_cast<std::size_t>(s)];
        if (sl.filled && sl.shot && sl.plan.hasAuxiliaryLayers()) {
            multiSlot = s;
            break;
        }
    }
    req(multiSlot >= 0, "At least one kit slot assembled from >= 2 distinct SOURCE segments");

    auto& sl = kit.slots[static_cast<std::size_t>(multiSlot)];
    const std::string bodyIdBefore = sl.candidateId;
    const std::string planIdBefore = sl.plan.planId;
    const auto pcmBefore = sl.shot->pcm;

    // Verify assembled PCM genuinely differs from Body-only single shot!
    const analysis::CandidateEntry* bodyCand = nullptr;
    for (const auto& c : idx->candidates) {
        if (c.id == bodyIdBefore) { bodyCand = &c; break; }
    }
    req(bodyCand != nullptr, "Body candidate exists in SourceIndex");
    const auto bodyOnly = prep.prepare(reader, *idx, *bodyCand, macros);
    double maxDiffBody = 0.0;
    for (std::size_t c = 0; c < std::min(pcmBefore.size(), bodyOnly->pcm.size()); ++c) {
        const std::size_t n = std::min(pcmBefore[c].size(), bodyOnly->pcm[c].size());
        for (std::size_t i = 0; i < n; ++i) {
            maxDiffBody = std::max(maxDiffBody, std::abs(pcmBefore[c][i] - bodyOnly->pcm[c][i]));
        }
    }
    req(maxDiffBody > 1e-4, "Assembled shot PCM differs audibly from single Body shot");

    // Lock Body, then run Replace Surface (via replaceSingleKitSlot which delegates when bodyLocked!)
    sl.bodyLocked = true;
    sl.plan.bodyLocked = true;
    core::ErrorCode code = core::ErrorCode::Ok;
    std::string reason;
    const bool swapped = app::replaceSingleKitSlot(
        reader, *idx, macros, 42, 1, static_cast<rhythm::SlotRole>(multiSlot), kit, code, reason,
        &prep, nullptr, rendering::AssemblyVersion::LayersV1);
    req(swapped, "Body-locked slot surface replacement succeeds");
    req(sl.candidateId == bodyIdBefore, "Body ID preserved after surface replacement");
    req(sl.plan.planId != planIdBefore, "Plan ID changed after surface replacement");

    double maxDiffSwap = 0.0;
    for (std::size_t c = 0; c < std::min(pcmBefore.size(), sl.shot->pcm.size()); ++c) {
        const std::size_t n = std::min(pcmBefore[c].size(), sl.shot->pcm[c].size());
        for (std::size_t i = 0; i < n; ++i) {
            maxDiffSwap = std::max(maxDiffSwap, std::abs(pcmBefore[c][i] - sl.shot->pcm[c][i]));
        }
    }
    req(maxDiffSwap > 1e-4, "PCM changed audibly after surface replacement with Body locked");

    std::cout << "SOUND-P2 SMOKE PASS: slot=" << multiSlot << " bodyId=" << bodyIdBefore
              << " planBefore=" << planIdBefore << " planAfter=" << sl.plan.planId
              << " maxDiffBody=" << maxDiffBody << " maxDiffSwap=" << maxDiffSwap << "\n";
    return 0;
}
