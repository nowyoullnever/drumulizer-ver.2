// Focused SOUND-P3 §6 minimal smoke check:
// Non-musical input with a single sharp impulse followed by sustained high-frequency friction.
// Processes the SAME ShotPlan twice through PreparationService::prepareAssembled:
//   1. XY=(0,0), Character=0.5 -> bit-exact identical to unshaped input shot.
//   2. XY=(0,0), Character=0.0 (left end) -> preserves start/leadFrames, first 4ms PCM, and total length,
//      while pulling the high-frequency (> 2.5kHz) energy temporal centroid noticeably earlier!
#include "app_service.hpp"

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

// Compute temporal centroid (in ms from leadFrames) of high-band (> 2.5 kHz) energy after leadFrames.
double highBandEnergyCentroidMs(const drum::Channels& pcm, int fs, int lead) {
    const int n = static_cast<int>(pcm[0].size());
    const double alpha = 1.0 - std::exp(-2.0 * pi * 2500.0 / static_cast<double>(fs));
    double num = 0.0, den = 0.0;
    for (const auto& ch : pcm) {
        double lp = 0.0;
        for (int i = 0; i < n; ++i) {
            const double x = ch[static_cast<std::size_t>(i)];
            lp += alpha * (x - lp);
            const double hi = x - lp;
            if (i >= lead) {
                const double e = hi * hi;
                const double ms = 1000.0 * static_cast<double>(i - lead) / static_cast<double>(fs);
                num += ms * e;
                den += e;
            }
        }
    }
    return (den > 1e-18) ? (num / den) : 0.0;
}
} // namespace

int main() {
    // 1.5s non-musical fixture: single crisp impulse at 0.25s + steady 4..12kHz high friction tail (15ms..185ms)
    drum::Signal sig(kFs * 3 / 2, 0.0);
    const int hit = kFs / 4;

    // Initial impulse + low-mid body (0..120ms)
    for (int i = 0; i < kFs / 6; ++i) {
        const double t = double(i) / kFs;
        sig[hit + i] = 0.55 * std::exp(-t / 0.004) * std::sin(2.0 * pi * 1400.0 * t) +
                       0.32 * std::exp(-t / 0.055) * std::sin(2.0 * pi * 160.0 * t);
    }
    // High-frequency friction (4..12kHz) peaking later around 30..160ms
    std::mt19937 rng(2026);
    std::uniform_real_distribution<double> uni(-1.0, 1.0);
    const double aLo = 1.0 - std::exp(-2.0 * pi * 4000.0 / kFs);
    double lp = 0.0;
    const int fStart = static_cast<int>(kFs * 0.012);
    const int fEnd = static_cast<int>(kFs * 0.185);
    for (int i = fStart; i < fEnd; ++i) {
        double x = uni(rng);
        lp += aLo * (x - lp);
        const double hp = x - lp;
        const double u = double(i - fStart) / double(fEnd - fStart);
        // Envelope gently peaks toward the middle-late region so compression clearly pulls centroid earlier
        const double env = std::sin(pi * u) * (0.55 + 0.45 * u);
        sig[hit + i] = std::clamp(sig[hit + i] + 0.34 * env * hp, -0.94, 0.94);
    }

    io::MemorySourceReader reader({sig, sig}, kFs, core::Role::Source);
    app::PreparationService prep;
    const auto idx = prep.scan(reader, {12, 50.0, analysis::SelectionVersion::MultiV1});
    req(idx && !idx->candidates.empty(), "Smoke fixture yields candidates");

    // Pick the candidate closest to the impulse at 0.25s
    const analysis::CandidateEntry* chosen = &idx->candidates.front();
    core::Frame bestDist = std::llabs(chosen->impactFrame - hit);
    for (const auto& c : idx->candidates) {
        const core::Frame d = std::llabs(c.impactFrame - hit);
        if (d < bestDist) {
            bestDist = d;
            chosen = &c;
        }
    }

    auto planned = rendering::planShot(*idx, *chosen, 1, 42, 0, false, nullptr);

    // Reference unshaped shot (off-v0) at XY=(0,0), Character=0.5, Identity=0.25, Punch=0.5, Decay=0.6
    rendering::MacroSettings mNeutral;
    mNeutral.identity = 0.25;
    mNeutral.punch = 0.50;
    mNeutral.decay = 0.60;
    mNeutral.character = 0.50;
    mNeutral.dirt = 0.0;
    mNeutral.materialX = 0.0;
    mNeutral.materialY = 0.0;

    const auto shotOff = prep.prepareAssembled(reader, *idx, planned.plan, mNeutral, nullptr, 0,
                                               planned.fallbacks, rendering::ShapeVersion::OffV0);
    const auto shotNeutral = prep.prepareAssembled(reader, *idx, planned.plan, mNeutral, nullptr, 0,
                                                   planned.fallbacks, rendering::ShapeVersion::ShapeV1);
    req(shotOff && shotNeutral, "Neutral shots rendered");
    req(shotOff->pcm == shotNeutral->pcm, "Neutral XY=(0,0), Character=0.5 exactly matches unshaped shot");

    // Left end Character=0.0 at XY=(0,0) with SAME ShotPlan!
    rendering::MacroSettings mLeft = mNeutral;
    mLeft.character = 0.0;
    const auto shotLeft = prep.prepareAssembled(reader, *idx, planned.plan, mLeft, nullptr, 0,
                                                planned.fallbacks, rendering::ShapeVersion::ShapeV1);
    req(shotLeft != nullptr, "Character=0.0 shaped shot rendered");
    req(shotLeft->leadFrames == shotNeutral->leadFrames, "leadFrames preserved");
    req(shotLeft->lengthFrames == shotNeutral->lengthFrames, "Total lengthFrames preserved");
    req(shotLeft->impactFrame == shotNeutral->impactFrame, "impactFrame preserved");
    req(shotLeft->settings == mLeft && shotLeft->settingsHash == mLeft.hash(),
        "Real user settings and settingsHash preserved");
    req(shotLeft->peak <= 0.950001, "Peak stays within 0.95 ceiling");

    // Verify pre-roll + first 4ms PCM is strictly untouched!
    const int protect4ms = static_cast<int>(std::floor(kFs * 0.004));
    double maxDiff4ms = 0.0;
    for (std::size_t c = 0; c < shotNeutral->pcm.size(); ++c) {
        for (int i = 0; i < shotNeutral->leadFrames + protect4ms; ++i) {
            maxDiff4ms = std::max(maxDiff4ms,
                                  std::abs(shotLeft->pcm[c][static_cast<std::size_t>(i)] -
                                           shotNeutral->pcm[c][static_cast<std::size_t>(i)]));
        }
    }
    req(maxDiff4ms <= 1e-12, "Pre-roll and first 4ms attack PCM strictly preserved");

    // Verify high-frequency (> 2.5 kHz) energy temporal centroid moves earlier!
    const double centNeutral = highBandEnergyCentroidMs(shotNeutral->pcm, kFs, shotNeutral->leadFrames);
    const double centLeft = highBandEnergyCentroidMs(shotLeft->pcm, kFs, shotLeft->leadFrames);
    req(centLeft < centNeutral - 2.0, "High-band energy temporal centroid pulled earlier at Character=0.0");

    // V2 must change the waveform after matching energy. A gain-only
    // implementation (even one with a different peak) fails this check.
    const rendering::MacroSettings defaults;
    const auto v2 = rendering::parseShapeVersion("shape-v2");
    auto getV2 = [&](const rendering::MacroSettings& m) {
        return prep.prepareAssembled(reader, *idx, planned.plan, m, nullptr, 0,
                                     planned.fallbacks, v2);
    };
    const auto center = getV2(defaults);
    const auto oldCenter = prep.prepareAssembled(reader, *idx, planned.plan, defaults, nullptr,
                                                0, planned.fallbacks, rendering::ShapeVersion::ShapeV1);
    req(center && oldCenter && center->pcm == oldCenter->pcm, "V2 default centre is transparent");
    for (int corner = 0; corner < 4; ++corner) {
        auto m = defaults;
        m.materialX = (corner & 1) ? 1.0 : -1.0;
        m.materialY = (corner & 2) ? 1.0 : -1.0;
        const auto z = getV2(m);
        req(z && z->lengthFrames == center->lengthFrames && z->leadFrames == center->leadFrames,
            "V2 preserves shot alignment and length");
        double xx = 0, yy = 0, xy = 0;
        for (std::size_t c = 0; c < z->pcm.size(); ++c) {
            for (int i = 0; i < z->lengthFrames; ++i) {
                const double x = center->pcm[c][i], y = z->pcm[c][i];
                req(std::isfinite(y) && std::abs(y) <= 0.950001, "V2 finite peak");
                if (i < z->leadFrames + protect4ms) req(x == y, "V2 keeps protected attack");
                else { xx += x*x; yy += y*y; xy += x*y; }
            }
        }
        req(xx > 0 && yy > 0 && std::abs(xy) < 0.995 * std::sqrt(xx*yy),
            "V2 corner must do more than change gain on the friction fixture");
    }
    req(getV2(defaults)->pcm == center->pcm, "V2 reset returns to original PCM");


    std::cout << "SOUND-P3 SMOKE PASS: neutralMatch=exact maxDiff4ms=" << maxDiff4ms
              << " len=" << shotLeft->lengthFrames << " hiCentroidMs=" << centNeutral << " -> "
              << centLeft << "\n";
    return 0;
}
