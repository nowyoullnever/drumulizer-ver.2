#include "app_service.hpp"
#include "core.hpp"
#include "rendering.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <numbers>
#include <numeric>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace d2;
using Signal = drum::Signal;
using PCM = drum::Channels;
constexpr double pi = std::numbers::pi;
constexpr int kFs = 48000;

void check(bool cond, const char* msg) {
    if (!cond) throw std::runtime_error(msg);
}

// Deterministic band-limited noise via simple 1-pole cascade (zero external dependencies).
Signal makeBandNoise(int fs, int len, double loHz, double hiHz, double targetRms, std::uint32_t seed) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> uni(-1.0, 1.0);
    Signal out(static_cast<std::size_t>(len), 0.0);
    const double aLo = (loHz > 0.0) ? (1.0 - std::exp(-2.0 * pi * loHz / fs)) : 0.0;
    const double aHi = (hiHz > 0.0 && hiHz < fs * 0.49) ? (1.0 - std::exp(-2.0 * pi * hiHz / fs)) : 1.0;
    double lpLo1 = 0.0, lpLo2 = 0.0, lpHi1 = 0.0, lpHi2 = 0.0;
    double sqSum = 0.0;
    for (int i = 0; i < len; ++i) {
        double x = uni(rng);
        if (loHz > 0.0) {
            lpLo1 += aLo * (x - lpLo1);
            lpLo2 += aLo * (lpLo1 - lpLo2);
            x -= lpLo2;
        }
        if (hiHz > 0.0 && hiHz < fs * 0.49) {
            lpHi1 += aHi * (x - lpHi1);
            lpHi2 += aHi * (lpHi1 - lpHi2);
            x = lpHi2;
        }
        out[static_cast<std::size_t>(i)] = x;
        sqSum += x * x;
    }
    const double curRms = std::sqrt(sqSum / std::max(1, len));
    const double g = (curRms > 1e-12) ? (targetRms / curRms) : 0.0;
    for (double& v : out) v = std::clamp(v * g, -0.98, 0.98);
    return out;
}

// Custom SourceReader with forced short-read injection or virtual 600s streaming.
class Virtual600sReader final : public io::SourceReader {
public:
    Virtual600sReader() {
        info_.contentFingerprint = "virtual-600s-sp109";
        info_.role = core::Role::Source;
        info_.sourceHz = kFs;
        info_.engineHz = kFs;
        info_.channels = 2;
        info_.totalSourceFrames = core::Frame(kFs) * 600;
        info_.firstSourceFrame = 0;
        info_.endSourceFrame = info_.totalSourceFrames;
        info_.engineFrames = info_.totalSourceFrames;
    }
    const io::SourceInfo& info() const noexcept override { return info_; }
    core::Frame read(core::Frame pos, core::Frame count, drum::Channels& dest, int off) const override {
        const core::Frame avail = std::max<core::Frame>(0, std::min(count, info_.engineFrames - pos));
        for (core::Frame i = 0; i < avail; ++i) {
            const core::Frame f = pos + i;
            // Place periodic varied bursts every 2 seconds without holding 600s in RAM!
            const core::Frame mod = f % (kFs * 2);
            const int secIdx = static_cast<int>(f / (kFs * 2));
            double v = 0.0;
            if (mod < kFs / 5) {
                const double t = static_cast<double>(mod) / kFs;
                const double hz = 90.0 + static_cast<double>((secIdx * 37) % 12) * 420.0;
                v = 0.55 * std::exp(-t / 0.045) * std::sin(2.0 * pi * hz * t);
            }
            dest[0][static_cast<std::size_t>(off + i)] = v;
            dest[1][static_cast<std::size_t>(off + i)] = v;
        }
        return avail;
    }
private:
    io::SourceInfo info_;
};

class FaultReader final : public io::SourceReader {
public:
    explicit FaultReader(const io::SourceReader& base, bool failShort)
        : base_(base), failShort_(failShort) {}
    const io::SourceInfo& info() const noexcept override { return base_.info(); }
    core::Frame read(core::Frame p, core::Frame n, drum::Channels& d, int o) const override {
        if (failShort_) return std::max<core::Frame>(0, n / 2);
        return base_.read(p, n, d, o);
    }
private:
    const io::SourceReader& base_;
    bool failShort_;
};

// ---------------- SP1-01: P0 baseline & legacy-v0 parity ----------------
void testSP1_01_LegacyParity() {
    std::vector<PCM> inputs;
    // Input 1: alternating 160Hz / 3000Hz stereo bursts
    {
        PCM p(2, Signal(kFs, 0.0));
        for (int i = 0; i < kFs; ++i) {
            int t = i % (kFs / 4);
            double f = (i / (kFs / 4)) % 2 ? 3000.0 : 160.0;
            p[0][i] = 0.65 * std::exp(-double(t) / (kFs * 0.03)) * std::cos(2.0 * pi * f * i / kFs);
            p[1][i] = -p[0][i];
        }
        inputs.push_back(std::move(p));
    }
    // Input 2: steady sine + attack burst
    {
        PCM p(1, Signal(kFs * 2, 0.0));
        for (int i = 0; i < kFs; ++i) p[0][i] = 0.25 * std::sin(2.0 * pi * 220.0 * i / kFs);
        for (int i = kFs; i < kFs * 2; ++i) {
            double t = double(i - kFs) / kFs;
            p[0][i] = 0.7 * std::exp(-t / 0.04) * std::sin(2.0 * pi * 1200.0 * t);
        }
        inputs.push_back(std::move(p));
    }
    // Input 3: 44.1 kHz multi-hit
    {
        const int fs44 = 44100;
        PCM p(1, Signal(fs44, 0.0));
        for (int h = 0; h < 4; ++h) {
            int st = h * (fs44 / 4);
            for (int i = 0; i < fs44 / 8 && st + i < fs44; ++i) {
                p[0][st + i] = 0.6 * std::exp(-double(i) / (fs44 * 0.025)) *
                               std::sin(2.0 * pi * (180.0 + h * 700.0) * i / fs44);
            }
        }
        inputs.push_back(std::move(p));
    }

    const std::array<int, 3> rates{kFs, kFs, 44100};
    for (std::size_t idxIn = 0; idxIn < inputs.size(); ++idxIn) {
        io::MemorySourceReader r(inputs[idxIn], rates[idxIn], core::Role::Source);
        analysis::IndexOptions legOpts;
        legOpts.selection = analysis::SelectionVersion::LegacyV0;
        const auto leg = analysis::scanSource(r, legOpts);
        // Independently verify against core::ref::shortlist (P0 ground truth!)
        const auto refRaw = core::ref::shortlist(leg.probes, 12);
        double maxRms = 0.0;
        for (const auto& pr : leg.probes) maxRms = std::max(maxRms, pr.rms);
        const double gFloor = std::max(1e-5, maxRms * 0.01);
        const int binLen = rates[idxIn] / 100;

        std::vector<std::string> expectedIds;
        std::vector<bool> expectedAtk;
        std::vector<core::Frame> expectedImp;
        for (const auto& rc : refRaw) {
            const int bIdx = rc.start / binLen;
            if (bIdx < 0 || bIdx >= static_cast<int>(leg.probes.size())) continue;
            if (leg.probes[static_cast<std::size_t>(bIdx)].rms < gFloor) continue;
            const auto w = analysis::gatherWindow(r, leg.probes[static_cast<std::size_t>(bIdx)], rc.attack);
            expectedIds.push_back(analysis::makeCandidateId(r.info().contentFingerprint,
                                                            r.info().firstSourceFrame,
                                                            r.info().endSourceFrame, rc.start, rc.attack));
            expectedAtk.push_back(rc.attack);
            expectedImp.push_back(w.base + w.hit);
        }
        check(leg.candidates.size() == expectedIds.size() && !expectedIds.empty(),
              "SP1-01 legacy-v0 candidate count matches P0 shortlist");
        for (std::size_t i = 0; i < expectedIds.size(); ++i) {
            check(leg.candidates[i].id == expectedIds[i] &&
                      leg.candidates[i].attack == expectedAtk[i] &&
                      leg.candidates[i].impactFrame == expectedImp[i],
                  "SP1-01 legacy-v0 ID/attack/impactFrame exact match");
        }
    }
}

// ---------------- SP1-02: Block sizes 257, 8192, 16384 + partial tail + determinism ----------------
void testSP1_02_BlockInvariance() {
    // Non-multiple of 480 (10ms bin) so last partial bin is exercised!
    const int n = kFs * 2 + 211;
    PCM pcm(2, Signal(static_cast<std::size_t>(n), 0.0));
    auto n1 = makeBandNoise(kFs, kFs / 2, 100, 400, 0.25, 11);
    auto n2 = makeBandNoise(kFs, kFs / 2, 3000, 9000, 0.25, 22);
    for (int i = 0; i < kFs / 2; ++i) {
        pcm[0][i] = n1[i];
        pcm[1][i] = n1[i] * 0.8;
    }
    for (int i = 0; i < kFs / 2; ++i) {
        pcm[0][kFs + i] = n2[i];
        pcm[1][kFs + i] = -n2[i];
    }
    io::MemorySourceReader r(pcm, kFs, core::Role::Source);

    const auto b257 = std::make_shared<analysis::BaseSourceScan>(analysis::scanBaseSource(r, nullptr, 257));
    const auto b8192 = std::make_shared<analysis::BaseSourceScan>(analysis::scanBaseSource(r, nullptr, 8192));
    const auto b16384 = std::make_shared<analysis::BaseSourceScan>(analysis::scanBaseSource(r, nullptr, 16384));

    check(b257->probes.size() == b8192->probes.size() && b8192->probes.size() == b16384->probes.size(),
          "SP1-02 probe count invariant across block sizes");
    check(b257->probes.back().bin == 211, "SP1-02 final incomplete bin emitted");

    const auto idxA = analysis::selectFromBaseScan(r, b257);
    const auto idxB = analysis::selectFromBaseScan(r, b8192);
    const auto idxC = analysis::selectFromBaseScan(r, b16384);

    check(idxA.candidates.size() == idxB.candidates.size() &&
              idxB.candidates.size() == idxC.candidates.size() && !idxA.candidates.empty(),
          "SP1-02 candidate count invariant across block sizes");
    for (std::size_t i = 0; i < idxA.candidates.size(); ++i) {
        check(idxA.candidates[i].id == idxB.candidates[i].id &&
                  idxB.candidates[i].id == idxC.candidates[i].id &&
                  idxA.candidates[i].impactFrame == idxC.candidates[i].impactFrame,
              "SP1-02 candidate ID/order/impactFrame invariant");
        for (std::size_t k = 0; k < 6; ++k) {
            check(std::abs(idxA.candidates[i].sourceFeatures.bandShare[k] -
                           idxC.candidates[i].sourceFeatures.bandShare[k]) <= 1e-6f,
                  "SP1-02 normalized features match within 1e-6");
        }
    }
    // 3x repeatability
    const auto r1 = analysis::scanSource(r);
    const auto r2 = analysis::scanSource(r);
    const auto r3 = analysis::scanSource(r);
    check(r1.candidates.size() == r3.candidates.size() && r1.candidates[0].id == r2.candidates[0].id &&
              r2.candidates[0].id == r3.candidates[0].id,
          "SP1-02 3x deterministic repeatability");
}

// ---------------- SP1-03: Silence, -86dBFS intro, 50ms input, first/last impulse ----------------
void testSP1_03_EdgeBounds() {
    // Silence -> 0 candidates
    {
        io::MemorySourceReader sil({Signal(kFs, 0.0)}, kFs, core::Role::Source);
        const auto idx = analysis::scanSource(sil);
        check(idx.silent && idx.candidates.empty(), "SP1-03 silence -> 0 candidates");
    }
    // -86 dBFS intro (1s) + strong signal (1s) -> 0 intro candidates
    {
        Signal s(kFs * 2, 0.0);
        for (int i = 0; i < kFs; ++i) s[i] = ((i % 13) == 0) ? 5e-5 : 0.0;
        for (int i = kFs; i < kFs * 2; ++i) {
            double t = double(i - kFs) / kFs;
            s[i] = 0.8 * std::exp(-t / 0.06) * std::sin(2.0 * pi * 140.0 * t);
        }
        io::MemorySourceReader r({s}, kFs, core::Role::Source);
        const auto idx = analysis::scanSource(r);
        check(!idx.candidates.empty(), "SP1-03 strong part produces candidates");
        for (const auto& c : idx.candidates) {
            check(c.binStartFrame >= kFs, "SP1-03 -86dBFS intro rejected");
        }
    }
    // 50ms valid input -> >= 1 candidate, 0 OOB reads
    {
        const int n50 = kFs / 20; // exact 50ms = 2400 frames
        Signal s(n50, 0.0);
        for (int i = 0; i < n50; ++i) s[i] = 0.6 * std::sin(2.0 * pi * 440.0 * i / kFs);
        io::MemorySourceReader r({s}, kFs, core::Role::Source);
        const auto idx = analysis::scanSource(r);
        check(!idx.silent && !idx.candidates.empty(), "SP1-03 50ms input yields candidate");
    }
    // First and last frame impulse
    {
        Signal s(kFs, 0.0);
        s[0] = 0.9;
        s[kFs - 1] = 0.9;
        io::MemorySourceReader r({s}, kFs, core::Role::Source);
        const auto idx = analysis::scanSource(r);
        check(idx.probes.size() == 100 && idx.probes.front().rms > 0.0 && idx.probes.back().rms > 0.0,
              "SP1-03 edge probes preserved");
        // Check last-frame impulse does NOT report a fake measured long decay!
        const auto mcLast = analysis::measureSourceCandidate(r, *idx.baseScan, idx.probes.back(), true);
        for (int b = 0; b < 4; ++b) {
            check(!mcLast.sourceFeatures.decayMeasured[static_cast<std::size_t>(b)],
                  "SP1-03 last-frame impulse does not claim measured decay");
        }
    }
}

// ---------------- SP1-04: Constant-RMS band transitions vs gain-only control ----------------
void testSP1_04_TransitionsVsGainControl() {
    // 2.5s signal with 4 exact band transitions at 0.5s, 1.0s, 1.5s, 2.0s at constant RMS 0.25!
    const int seg = kFs / 2; // 0.5s
    const std::array<std::pair<double, double>, 5> bands{
        {{40, 170}, {3500, 9000}, {180, 480}, {4000, 12000}, {60, 160}}};
    Signal transSig(seg * 5, 0.0);
    for (int k = 0; k < 5; ++k) {
        auto b = makeBandNoise(kFs, seg, bands[k].first, bands[k].second, 0.25, 100u + static_cast<unsigned>(k));
        std::copy(b.begin(), b.end(), transSig.begin() + k * seg);
    }
    io::MemorySourceReader rTrans({transSig}, kFs, core::Role::Source);
    const auto idxTrans = analysis::scanSource(rTrans);

    int hits = 0;
    const core::Frame tol = kFs * 20 / 1000; // +-20ms
    for (int tIdx = 1; tIdx <= 4; ++tIdx) {
        const core::Frame expected = tIdx * seg;
        bool matched = false;
        for (const auto& c : idxTrans.candidates) {
            if (std::llabs(c.binStartFrame - expected) <= tol && c.sourceFeatures.evidence[4] > 0.1f) {
                matched = true;
                break;
            }
        }
        if (matched) ++hits;
    }
    if (hits < 3) {
        std::cerr << "  SP1-04 debug: hits=" << hits << " passTrans=" << idxTrans.pathPassCounts[4]
                  << " cands=" << idxTrans.candidates.size() << "\n";
        for (const auto& c : idxTrans.candidates) {
            std::cerr << "    bin=" << c.binIndex << " frame=" << c.binStartFrame
                      << " ev=[" << c.sourceFeatures.evidence[0] << "," << c.sourceFeatures.evidence[1]
                      << "," << c.sourceFeatures.evidence[2] << "," << c.sourceFeatures.evidence[3]
                      << "," << c.sourceFeatures.evidence[4] << "]\n";
        }
    }
    check(hits >= 3, "SP1-04 >= 3/4 constant-RMS band transitions found within +-20ms");

    // Control: SAME single band throughout, only gain jumps at 0.5, 1.0, 1.5, 2.0s!
    Signal gainSig = makeBandNoise(kFs, seg * 5, 500, 1400, 0.20, 777);
    const std::array<double, 5> gains{0.28, 0.78, 0.32, 0.82, 0.36};
    for (int k = 0; k < 5; ++k) {
        for (int i = 0; i < seg; ++i) {
            gainSig[k * seg + i] = std::clamp(gainSig[k * seg + i] * gains[k], -0.95, 0.95);
        }
    }
    io::MemorySourceReader rGain({gainSig}, kFs, core::Role::Source);
    const auto idxGain = analysis::scanSource(rGain);
    int falseTrans = 0;
    for (int tIdx = 1; tIdx <= 4; ++tIdx) {
        const core::Frame expected = tIdx * seg;
        for (const auto& c : idxGain.candidates) {
            if (std::llabs(c.binStartFrame - expected) <= tol && c.sourceFeatures.evidence[4] > 0.1f) {
                ++falseTrans;
            }
        }
    }
    check(falseTrans == 0, "SP1-04 gain-only control has 0 Transition false detections");
}

// ---------------- SP1-05: Sustain, Friction, Tail, Attack separated + truncated T20 ----------------
void testSP1_05_FourMaterialSegments() {
    // 4 segments of 1.0s each:
    // [0..1s]: steady 220Hz sustain
    // [1..2s]: broadband high friction noise (3500..12000Hz)
    // [2..3s]: attack at 2.1s with long 180ms exponential tail
    // [3..4s]: sharp short attack at 3.2s (15ms decay) + interrupting attack 40ms later at 3.24s
    Signal s(kFs * 4, 0.0);
    for (int i = 0; i < kFs - kFs / 10; ++i) {
        s[i] = 0.30 * std::sin(2.0 * pi * 220.0 * i / kFs);
    }
    auto fric = makeBandNoise(kFs, kFs * 8 / 10, 3500, 12000, 0.25, 303);
    std::copy(fric.begin(), fric.end(), s.begin() + kFs + kFs / 10);

    const int tailStart = kFs * 2 + kFs / 10;
    for (int i = 0; i < kFs * 7 / 10; ++i) {
        double t = double(i) / kFs;
        s[tailStart + i] = 0.70 * std::exp(-t / 0.16) * std::sin(2.0 * pi * 300.0 * t);
    }
    const int atkStart = kFs * 3 + kFs / 5;
    for (int i = 0; i < kFs / 10; ++i) {
        double t = double(i) / kFs;
        s[atkStart + i] = 0.85 * std::exp(-t / 0.015) * std::sin(2.0 * pi * 180.0 * t);
    }

    io::MemorySourceReader r({s}, kFs, core::Role::Source);
    const auto idx = analysis::scanSource(r);

    bool hasSustain = false, hasFriction = false, hasTail = false, hasAttack = false;
    for (const auto& c : idx.candidates) {
        const auto& ev = c.sourceFeatures.evidence;
        if (c.binStartFrame < kFs && ev[1] >= 0.4f) hasSustain = true;
        if (c.binStartFrame >= kFs && c.binStartFrame < kFs * 2 && ev[2] >= 0.3f) hasFriction = true;
        if (c.binStartFrame >= kFs * 2 && c.binStartFrame < kFs * 3 && ev[3] >= 0.3f) hasTail = true;
        if (c.binStartFrame >= kFs * 3 && ev[0] >= 0.4f) hasAttack = true;
    }
    check(hasSustain && hasFriction && hasTail && hasAttack,
          "SP1-05 sustain, friction, tail, and attack segments each discovered");

    // Truncated T20: 150ms decay interrupted by next attack at 35ms -> decayMeasured == false!
    Signal truncSig(kFs, 0.0);
    for (int i = 0; i < kFs / 2; ++i) {
        double t = double(i) / kFs;
        truncSig[kFs / 10 + i] = 0.35 * std::exp(-t / 0.18) * std::sin(2.0 * pi * 400.0 * t);
    }
    // Interrupting loud attack 35ms later (keep combined peak safely <= 0.92!)
    const int intr = kFs / 10 + kFs * 35 / 1000;
    for (int i = 0; i < kFs / 20; ++i) {
        truncSig[intr + i] = std::clamp(
            truncSig[intr + i] + 0.62 * std::exp(-double(i) / (kFs * 0.008)), -0.95, 0.95);
    }
    io::MemorySourceReader rTr({truncSig}, kFs, core::Role::Source);
    const auto baseTr = analysis::scanBaseSource(rTr);
    const int firstBin = (kFs / 10) / (kFs / 100);
    const auto mc = analysis::measureSourceCandidate(rTr, baseTr, baseTr.probes[static_cast<std::size_t>(firstBin)], true);
    check(mc.sourceFeatures.truncationReason == "next_attack" && !mc.sourceFeatures.decayMeasured[1],
          "SP1-05 T20 truncated by next attack reports decayMeasured=false");
}

// ---------------- SP1-06: 60Hz vs 140Hz low resolution + 44.1/48/96kHz consistency ----------------
void testSP1_06_LowResolutionAndSampleRates() {
    auto makeTone = [](int fs, double hz) {
        Signal s(static_cast<std::size_t>(fs), 0.0);
        for (int i = 0; i < fs; ++i) s[i] = 0.5 * std::sin(2.0 * pi * hz * i / fs);
        return s;
    };

    for (int fs : {44100, 48000, 96000}) {
        io::MemorySourceReader r60({makeTone(fs, 60.0)}, fs, core::Role::Source);
        io::MemorySourceReader r140({makeTone(fs, 140.0)}, fs, core::Role::Source);
        const auto idx60 = analysis::scanSource(r60);
        const auto idx140 = analysis::scanSource(r140);
        check(!idx60.candidates.empty() && !idx140.candidates.empty(), "SP1-06 tone candidates found");
        const auto& sf60 = idx60.candidates.front().sourceFeatures;
        const auto& sf140 = idx140.candidates.front().sourceFeatures;
        if (!(sf60.longWindowValid && sf60.low40to90 > sf60.low90to180)) {
            std::cerr << "  SP1-06 debug fs=" << fs << " bin=" << idx60.candidates.front().binIndex
                      << " obsMs=" << sf60.observedMs << " trunc=" << sf60.truncationReason
                      << " longValid=" << sf60.longWindowValid
                      << " low40_90=" << sf60.low40to90 << " low90_180=" << sf60.low90to180
                      << " strongAtks=" << idx60.baseScan->strongAttackBins.size() << "\n";
        }
        check(sf60.longWindowValid && sf60.low40to90 > sf60.low90to180,
              "SP1-06 60Hz dominates 40-90Hz sub-band");
        check(sf140.longWindowValid && sf140.low90to180 > sf140.low40to90,
              "SP1-06 140Hz dominates 90-180Hz sub-band");
    }

    // 44.1 vs 48 kHz 6-band distribution L1/2 difference <= 0.10 on identical composite signal!
    auto makeComposite = [](int fs) {
        Signal s(static_cast<std::size_t>(fs), 0.0);
        for (int i = 0; i < fs; ++i) {
            double t = double(i) / fs;
            s[i] = 0.25 * std::sin(2.0 * pi * 120.0 * t) +
                   0.20 * std::sin(2.0 * pi * 900.0 * t) +
                   0.15 * std::sin(2.0 * pi * 5500.0 * t);
        }
        return s;
    };
    io::MemorySourceReader r44({makeComposite(44100)}, 44100, core::Role::Source);
    io::MemorySourceReader r48({makeComposite(48000)}, 48000, core::Role::Source);
    const auto i44 = analysis::scanSource(r44);
    const auto i48 = analysis::scanSource(r48);
    double l1 = 0.0;
    for (std::size_t b = 0; b < 6; ++b) {
        l1 += std::abs(i44.candidates.front().sourceFeatures.bandShare[b] -
                       i48.candidates.front().sourceFeatures.bandShare[b]);
    }
    check(0.5 * l1 <= 0.10, "SP1-06 44.1k vs 48k 6-band L1/2 diff <= 0.10");
}

// ---------------- SP1-07: Mono, identical stereo, anti-phase, one-channel silent ----------------
void testSP1_07_StereoCorrelation() {
    Signal base(kFs, 0.0);
    for (int i = 0; i < kFs; ++i) {
        double t = double(i) / kFs;
        base[i] = 0.6 * std::exp(-t / 0.12) * std::sin(2.0 * pi * 260.0 * t);
    }

    io::MemorySourceReader rMono({base}, kFs, core::Role::Source);
    io::MemorySourceReader rSame({base, base}, kFs, core::Role::Source);
    Signal inv = base;
    for (double& v : inv) v = -v;
    io::MemorySourceReader rAnti({base, inv}, kFs, core::Role::Source);
    io::MemorySourceReader rOneSil({base, Signal(kFs, 0.0)}, kFs, core::Role::Source);

    const auto iMono = analysis::scanSource(rMono);
    const auto iSame = analysis::scanSource(rSame);
    const auto iAnti = analysis::scanSource(rAnti);
    const auto iOne = analysis::scanSource(rOneSil);

    check(!iAnti.silent && !iAnti.candidates.empty(), "SP1-07 anti-phase stereo has 0 energy loss");
    check(!iMono.candidates.front().sourceFeatures.stereoValid, "SP1-07 mono stereoCorr invalid");
    check(!iOne.candidates.front().sourceFeatures.stereoValid, "SP1-07 one-channel silent stereoCorr invalid");
    check(iSame.candidates.front().sourceFeatures.stereoValid &&
              std::abs(iSame.candidates.front().sourceFeatures.stereoCorr - 1.0f) <= 1e-5f,
          "SP1-07 identical stereo corr == +1 +- 1e-5");
    check(iAnti.candidates.front().sourceFeatures.stereoValid &&
              std::abs(iAnti.candidates.front().sourceFeatures.stereoCorr + 1.0f) <= 1e-5f,
          "SP1-07 anti-phase stereo corr == -1 +- 1e-5");
}

// ---------------- SP1-08: Repeated clones vs diverse materials (independent ground-truth groups) ----------------
void testSP1_08_DiversityAndDuplicateRate() {
    // Construct 12-second fixture with:
    // - 7 loud IDENTICAL clone hits (Group 0) spread across regions
    // - 5 distinct material groups (Groups 1..5) at quieter-but-valid RMS placed in other time slots!
    const int totalSec = 12;
    Signal s(kFs * totalSec, 0.0);

    struct GroupInterval { int groupId; core::Frame start; core::Frame end; };
    std::vector<GroupInterval> gt;

    // Group 0: 7 identical loud 100Hz thumps at 0.2, 1.2, 2.2, 3.2, 4.2, 5.2, 6.2s
    Signal cloneHit(kFs / 5, 0.0);
    for (int i = 0; i < kFs / 5; ++i) {
        double t = double(i) / kFs;
        cloneHit[i] = 0.85 * std::exp(-t / 0.04) * std::sin(2.0 * pi * 100.0 * t);
    }
    for (int k = 0; k < 7; ++k) {
        int st = k * kFs + kFs / 5;
        std::copy(cloneHit.begin(), cloneHit.end(), s.begin() + st);
        gt.push_back({0, st - kFs / 50, st + kFs / 4});
    }

    // Group 1: mid-high snare-like crack at 0.6s (moderate level)
    {
        int st = kFs * 6 / 10;
        auto sn = makeBandNoise(kFs, kFs / 6, 800, 3200, 0.30, 801);
        for (int i = 0; i < kFs / 6; ++i) s[st + i] = sn[i] * std::exp(-double(i) / (kFs * 0.035));
        gt.push_back({1, st - kFs / 50, st + kFs / 5});
    }
    // Group 2: crisp high friction burst at 7.3s
    {
        int st = kFs * 7 + kFs * 3 / 10;
        auto hi = makeBandNoise(kFs, kFs / 4, 4500, 12000, 0.25, 802);
        for (int i = 0; i < kFs / 4; ++i) s[st + i] = hi[i] * std::exp(-double(i) / (kFs * 0.06));
        gt.push_back({2, st - kFs / 50, st + kFs / 3});
    }
    // Group 3: steady harmonic sustain pad (320Hz + 640Hz) at 8.2..9.0s
    {
        int st = kFs * 8 + kFs / 5;
        for (int i = 0; i < kFs * 8 / 10; ++i) {
            double t = double(i) / kFs;
            s[st + i] = 0.28 * (0.7 * std::sin(2.0 * pi * 320.0 * t) + 0.3 * std::sin(2.0 * pi * 640.0 * t));
        }
        gt.push_back({3, st, st + kFs * 8 / 10});
    }
    // Group 4: constant-RMS spectral transition (120Hz -> 5500Hz) at 9.5..10.5s
    {
        int st = kFs * 9 + kFs / 2;
        auto lo = makeBandNoise(kFs, kFs / 2, 60, 170, 0.24, 804);
        auto hi = makeBandNoise(kFs, kFs / 2, 4000, 11000, 0.24, 805);
        std::copy(lo.begin(), lo.end(), s.begin() + st);
        std::copy(hi.begin(), hi.end(), s.begin() + st + kFs / 2);
        gt.push_back({4, st, st + kFs});
    }
    // Group 5: resonant decaying metallic bell (1800Hz + 2900Hz) at 11.1..11.8s
    {
        int st = kFs * 11 + kFs / 10;
        for (int i = 0; i < kFs * 7 / 10; ++i) {
            double t = double(i) / kFs;
            s[st + i] = 0.35 * std::exp(-t / 0.14) *
                        (0.6 * std::sin(2.0 * pi * 1800.0 * t) + 0.4 * std::sin(2.0 * pi * 2900.0 * t));
        }
        gt.push_back({5, st - kFs / 50, st + kFs * 7 / 10});
    }

    auto groupOf = [&](core::Frame frame) -> int {
        for (const auto& g : gt) {
            if (frame >= g.start && frame <= g.end) return g.groupId;
        }
        return -1; // outside ground-truth intervals: never counted as a new unique group!
    };

    io::MemorySourceReader r({s}, kFs, core::Role::Source);
    const auto leg = analysis::scanSource(r, {12, 50.0, analysis::SelectionVersion::LegacyV0});
    const auto mul = analysis::scanSource(r, {12, 50.0, analysis::SelectionVersion::MultiV1});
    check(!leg.candidates.empty() && !mul.candidates.empty(), "SP1-08 both versions found candidates");

    auto evalList = [&](const std::vector<analysis::CandidateEntry>& list, std::size_t topK) {
        const std::size_t n = std::min(topK, list.size());
        std::set<int> uniq;
        for (std::size_t i = 0; i < n; ++i) {
            int g = groupOf(list[i].impactFrame);
            if (g >= 0) uniq.insert(g);
        }
        const double dupRate = (n > 0) ? (1.0 - static_cast<double>(uniq.size()) / static_cast<double>(n)) : 1.0;
        return std::pair<std::size_t, double>{uniq.size(), dupRate};
    };

    const std::size_t topK = std::min<std::size_t>({12, leg.candidates.size(), mul.candidates.size()});
    const auto [legUniqTop, legDupTop] = evalList(leg.candidates, topK);
    const auto [mulUniqTop, mulDupTop] = evalList(mul.candidates, topK);
    const auto [legUniqAll, legDupAll] = evalList(leg.candidates, leg.candidates.size());
    const auto [mulUniqAll, mulDupAll] = evalList(mul.candidates, mul.candidates.size());

    std::cout << "  SP1-08 Top-" << topK << ": legacy groups=" << legUniqTop << " dupRate=" << legDupTop
              << " | multi-v1 groups=" << mulUniqTop << " dupRate=" << mulDupTop << "\n";
    std::cout << "  SP1-08 Full:   legacy groups=" << legUniqAll << " dupRate=" << legDupAll
              << " | multi-v1 groups=" << mulUniqAll << " dupRate=" << mulDupAll << "\n";

    check(mulUniqAll >= 4 && mulUniqTop >= 4, "SP1-08 multi-v1 finds >= 4 distinct groups");
    check(mulDupTop < legDupTop || mulUniqTop > legUniqTop,
          "SP1-08 multi-v1 improves duplicate rate / group diversity over legacy-v0");
    check(mulUniqAll >= legUniqAll, "SP1-08 multi-v1 material coverage >= legacy-v0");
}

// ---------------- SP1-09: Multi-path merge + 600s virtual streaming budgets ----------------
void testSP1_09_BudgetsAnd600s() {
    Virtual600sReader r600;
    app::PreparationService svc;
    const auto idx = svc.scan(r600, {12, 50.0, analysis::SelectionVersion::MultiV1});
    check(idx->probes.size() == 60000, "SP1-09 600s produces exact 60,000 probes");
    check(idx->coarseCount <= 96, "SP1-09 coarse count <= 96");
    check(idx->detailedCount <= 24 && idx->candidates.size() <= 24, "SP1-09 detailed & final <= 24");
    check(svc.stats.splits == 0, "SP1-09 0 STN split calls during scan/index");

    // 0 duplicate IDs & >= 50ms spacing between all pairs!
    std::set<std::string> ids;
    for (std::size_t i = 0; i < idx->candidates.size(); ++i) {
        check(ids.insert(idx->candidates[i].id).second, "SP1-09 no duplicate candidate IDs");
        for (std::size_t j = i + 1; j < idx->candidates.size(); ++j) {
            check(std::llabs(idx->candidates[i].binStartFrame - idx->candidates[j].binStartFrame) >= kFs / 20,
                  "SP1-09 50ms overlap suppression respected");
        }
    }
}

// ---------------- SP1-10: Role Top-3 accuracy + role-aware single-slot replacement ----------------
void testSP1_10_RoleAffinityAndReplacement() {
    // Build 8-second fixture with 2 clear examples of each of the 4 roles:
    // Kick (0.2s, 4.2s): 70Hz punchy thump
    // Snare (1.2s, 5.2s): 450Hz body + 1.2-3kHz snappy noise burst
    // Hat (2.2s, 6.2s): 6-14kHz short metallic broadband burst
    // Texture (3.0..3.8s, 7.0..7.8s): sustained evolving pad with mid-band transition
    Signal s(kFs * 8, 0.0);

    auto addKick = [&](int st) {
        for (int i = 0; i < kFs / 4; ++i) {
            double t = double(i) / kFs;
            s[st + i] = 0.85 * std::exp(-t / 0.07) * std::sin(2.0 * pi * (130.0 * std::exp(-t * 14.0) + 58.0) * t);
        }
    };
    auto addSnare = [&](int st, std::uint32_t seed) {
        auto nz = makeBandNoise(kFs, kFs / 5, 600, 3200, 0.24, seed);
        for (int i = 0; i < kFs / 5; ++i) {
            double t = double(i) / kFs;
            s[st + i] = std::clamp((0.38 * std::sin(2.0 * pi * 420.0 * t) + 0.55 * nz[i]) * std::exp(-t / 0.035),
                                   -0.95, 0.95);
        }
    };
    auto addHat = [&](int st, std::uint32_t seed) {
        auto nz = makeBandNoise(kFs, kFs / 8, 5000, 14000, 0.28, seed);
        for (int i = 0; i < kFs / 8; ++i) {
            double t = double(i) / kFs;
            s[st + i] = std::clamp(nz[i] * std::exp(-t / 0.022), -0.95, 0.95);
        }
    };
    auto addTex = [&](int st, std::uint32_t seed) {
        auto a = makeBandNoise(kFs, kFs * 4 / 10, 250, 900, 0.25, seed);
        auto b = makeBandNoise(kFs, kFs * 4 / 10, 2500, 7500, 0.25, seed + 1);
        for (int i = 0; i < kFs * 4 / 10; ++i) s[st + i] = a[i];
        for (int i = 0; i < kFs * 4 / 10; ++i) s[st + kFs * 4 / 10 + i] = b[i];
    };

    addKick(kFs / 5);
    addSnare(kFs + kFs / 5, 1001);
    addHat(kFs * 2 + kFs / 5, 1002);
    addTex(kFs * 3, 1003);
    addKick(kFs * 4 + kFs / 5);
    addSnare(kFs * 5 + kFs / 5, 1004);
    addHat(kFs * 6 + kFs / 5, 1005);
    addTex(kFs * 7, 1006);

    io::MemorySourceReader r({s}, kFs, core::Role::Source);
    app::PreparationService svc;
    const auto idx = svc.scan(r, {12, 50.0, analysis::SelectionVersion::MultiV1});
    check(idx->candidates.size() >= 8, "SP1-10 sufficient candidates discovered");

    auto inRoleRegion = [](int role, core::Frame f) {
        const int sec = static_cast<int>(f / kFs);
        if (role == 0) return sec == 0 || sec == 4;
        if (role == 1) return sec == 1 || sec == 5;
        if (role == 2) return sec == 2 || sec == 6;
        return sec == 3 || sec == 7;
    };

    for (int role = 0; role < 4; ++role) {
        std::vector<std::size_t> order(idx->candidates.size());
        std::iota(order.begin(), order.end(), 0);
        std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
            return idx->candidates[a].sourceFeatures.affinity[static_cast<std::size_t>(role)] >
                   idx->candidates[b].sourceFeatures.affinity[static_cast<std::size_t>(role)];
        });
        bool top3Hit = false;
        for (std::size_t k = 0; k < std::min<std::size_t>(3, order.size()); ++k) {
            if (inRoleRegion(role, idx->candidates[order[k]].impactFrame)) {
                top3Hit = true;
                break;
            }
        }
        check(top3Hit, "SP1-10 pre-designated role material appears in Top-3 affinity");
    }

    // Build KIT & test single-slot replacement keeps other 3 slots' IDs and PCM identical!
    auto kit = app::buildActiveKit(r, *idx, {}, 42, 0, nullptr, false, {}, {}, nullptr, &svc);
    const auto origKit = kit;
    core::ErrorCode code = core::ErrorCode::Ok;
    std::string reason;
    check(app::replaceSingleKitSlot(r, *idx, {}, 42, 1, rhythm::SlotRole::Snare, kit, code, reason, &svc),
          "SP1-10 replaceSingleKitSlot succeeds");
    check(kit.slots[1].candidateId != origKit.slots[1].candidateId, "SP1-10 replaced snare slot");
    for (int i : {0, 2, 3}) {
        check(kit.slots[i].candidateId == origKit.slots[i].candidateId &&
                  kit.slots[i].shot->pcm == origKit.slots[i].shot->pcm,
              "SP1-10 other 3 slots ID and PCM completely untouched");
    }
}

// ---------------- SP1-11: Sensitivity 10->50->95->50 reuse + macro/TARGET zero rescan ----------------
void testSP1_11_SensitivityCacheReuse() {
    PCM pcm(2, Signal(kFs * 2, 0.0));
    for (int h = 0; h < 6; ++h) {
        int st = h * (kFs / 3);
        for (int i = 0; i < kFs / 6 && st + i < kFs * 2; ++i) {
            double t = double(i) / kFs;
            pcm[0][st + i] = 0.6 * std::exp(-t / 0.04) * std::sin(2.0 * pi * (140.0 + h * 500.0) * t);
            pcm[1][st + i] = pcm[0][st + i];
        }
    }
    io::MemorySourceReader r(pcm, kFs, core::Role::Source);
    app::PreparationService svc;

    const auto i10 = svc.scan(r, {12, 10.0, analysis::SelectionVersion::MultiV1});
    const auto i50a = svc.scan(r, {12, 50.0, analysis::SelectionVersion::MultiV1});
    const auto i95 = svc.scan(r, {12, 95.0, analysis::SelectionVersion::MultiV1});
    const auto i50b = svc.scan(r, {12, 50.0, analysis::SelectionVersion::MultiV1});

    check(svc.stats.baseScans == 1 && svc.stats.baseScanHits >= 3,
          "SP1-11 base scan executed strictly ONCE across sensitivity changes");
    check(svc.stats.featureHits > 0, "SP1-11 cached candidate features reused without re-measurement");
    check(i50a->candidates.size() == i50b->candidates.size(), "SP1-11 sensitivity 50 return count matches");
    for (std::size_t i = 0; i < i50a->candidates.size(); ++i) {
        check(i50a->candidates[i].id == i50b->candidates[i].id, "SP1-11 sensitivity 50 return ID/order exact");
    }

    const auto scansBefore = svc.stats.baseScans.load();
    const auto selectsBefore = svc.stats.selectCalls.load();
    rendering::MacroSettings m;
    m.decay = 0.75;
    (void)svc.prepare(r, *i50b, i50b->candidates.front(), m);
    io::MemorySourceReader tgt(pcm, kFs, core::Role::Target);
    (void)svc.target(tgt);
    check(svc.stats.baseScans == scansBefore && svc.stats.selectCalls == selectsBefore,
          "SP1-11 macro & TARGET changes trigger 0 SOURCE rescans");
}

// ---------------- SP1-12: Locks, sessions (legacy-v0 / multi-v1 / unknown / mismatch) ----------------
void testSP1_12_SessionsAndLocks() {
    const auto tmpDir = std::filesystem::temp_directory_path() / "d2_sp1_12";
    std::filesystem::remove_all(tmpDir);
    std::filesystem::create_directories(tmpDir);

    // 1. Legacy session JSON without sourceSelectionVersion loads as legacy-v0!
    app::SessionFileState legSt;
    legSt.sourceSelectionVersion = "";
    const auto legPath = tmpDir / "legacy.json";
    {
        app::saveSessionJson(legPath, legSt);
        // Strip sourceSelectionVersion line to simulate a true P0 session file!
        std::ifstream in(legPath);
        std::string txt((std::istreambuf_iterator<char>(in)), {});
        auto pos = txt.find(",\n  \"sourceSelectionVersion\"");
        if (pos != std::string::npos) {
            auto end = txt.find('\n', pos + 2);
            txt.erase(pos, end - pos);
        }
        std::ofstream out(legPath, std::ios::binary | std::ios::trunc);
        out << txt;
    }
    const auto loadedLeg = app::loadSessionJson(legPath);
    check(loadedLeg.sourceSelectionVersion == analysis::kSelectionLegacy,
          "SP1-12 P0 session without field loads as legacy-v0");

    // 2. New multi-v1 session roundtrips cleanly!
    app::SessionFileState mulSt;
    mulSt.sourceSelectionVersion = std::string(analysis::kSelectionMulti);
    mulSt.slotLocks = {true, false, true, false};
    mulSt.kitCandidateIds = {"atk-aaaaaaaaaaaa", "sus-bbbbbbbbbbbb", "atk-cccccccccccc", "sus-dddddddddddd"};
    const auto mulPath = tmpDir / "multi.json";
    app::saveSessionJson(mulPath, mulSt);
    const auto loadedMul = app::loadSessionJson(mulPath);
    check(loadedMul.sourceSelectionVersion == analysis::kSelectionMulti &&
              loadedMul.slotLocks == mulSt.slotLocks &&
              loadedMul.kitCandidateIds == mulSt.kitCandidateIds,
          "SP1-12 multi-v1 session roundtrips identically");

    // 3. Unknown sourceSelectionVersion rejected explicitly!
    const auto badPath = tmpDir / "unknown.json";
    {
        app::SessionFileState badSt = mulSt;
        badSt.sourceSelectionVersion = "future-v99";
        app::saveSessionJson(badPath, badSt);
    }
    bool threwUnknown = false;
    try { (void)app::loadSessionJson(badPath); }
    catch (const core::EngineError& e) { threwUnknown = (e.code() == core::ErrorCode::InputInvalid); }
    check(threwUnknown, "SP1-12 unknown sourceSelectionVersion rejected with InputInvalid");

    // 4. Protected locked ID outside top-24 budget is preserved across sensitivity change!
    Signal s(kFs * 2, 0.0);
    for (int i = 0; i < kFs * 2; ++i) {
        double t = double(i) / kFs;
        s[i] = 0.5 * std::sin(2.0 * pi * 200.0 * t);
    }
    io::MemorySourceReader r({s}, kFs, core::Role::Source);
    app::PreparationService svc;
    const auto i50 = svc.scan(r, {12, 50.0, analysis::SelectionVersion::MultiV1});
    const std::string lockedId = i50->candidates.front().id;
    const auto shotA = svc.prepare(r, *i50, i50->candidates.front(), {});
    analysis::IndexOptions lowOpts{12, 5.0, analysis::SelectionVersion::MultiV1, {lockedId}, false};
    const auto iLow = svc.scan(r, lowOpts);
    auto it = std::find_if(iLow->candidates.begin(), iLow->candidates.end(),
                           [&](const auto& c) { return c.id == lockedId; });
    check(it != iLow->candidates.end(), "SP1-12 locked protected ID preserved across sensitivity");
    const auto shotB = svc.prepare(r, *iLow, *it, {});
    check(shotA->pcm == shotB->pcm, "SP1-12 locked candidate PCM preserved identically");

    std::filesystem::remove_all(tmpDir);
}

// ---------------- SP1-13: Short read, mid-scan cancel, retry cleanliness ----------------
void testSP1_13_ShortReadAndCancel() {
    Signal s(kFs, 0.0);
    for (int i = 0; i < kFs; ++i) s[i] = 0.5 * std::sin(2.0 * pi * 300.0 * i / kFs);
    io::MemorySourceReader okR({s}, kFs, core::Role::Source);
    FaultReader badR(okR, true);
    app::PreparationService svc;

    bool threwShort = false;
    try { (void)svc.scan(badR); }
    catch (const core::EngineError& e) { threwShort = (e.code() == core::ErrorCode::ReadShort); }
    check(threwShort && svc.stats.baseScanHits == 0 && svc.stats.selectHits == 0,
          "SP1-13 short read rejected without registering incomplete index");

    core::CancelToken tok;
    tok.cancel();
    bool threwCancel = false;
    try { (void)svc.scan(okR, {}, &tok); }
    catch (const core::EngineError& e) { threwCancel = (e.code() == core::ErrorCode::Cancelled); }
    check(threwCancel, "SP1-13 cancelled scan throws Cancelled");

    // Clean retry succeeds!
    const auto idx = svc.scan(okR);
    check(!idx->silent && !idx->candidates.empty(), "SP1-13 retry after failure/cancel succeeds cleanly");
}

// ---------------- SP1-14: Shot PCM parity vs P0 (<= 1e-12) & Transfer regression ----------------
void testSP1_14_ShotParityAndTransfer() {
    PCM pcm(2, Signal(kFs, 0.0));
    for (int i = 0; i < kFs; ++i) {
        int t = i % (kFs / 4);
        double hz = (i / (kFs / 4)) % 2 ? 3200.0 : 120.0;
        pcm[0][i] = 0.7 * std::exp(-double(t) / (kFs * 0.04)) * std::cos(2.0 * pi * hz * t / kFs);
        pcm[1][i] = pcm[0][i];
    }
    io::MemorySourceReader r(pcm, kFs, core::Role::Source);
    app::PreparationService svc;
    const auto idx = svc.scan(r, {12, 50.0, analysis::SelectionVersion::MultiV1});
    check(!idx->candidates.empty(), "SP1-14 candidates available");

    rendering::MacroSettings macros;
    macros.identity = 0.62;
    macros.punch = 0.72;
    macros.decay = 0.48;
    const auto& c = idx->candidates.front();
    const auto shot = svc.prepare(r, *idx, c, macros);

    // Direct P0 reference render for same window, attack, macros: max abs diff <= 1e-12!
    const auto win = analysis::gatherWindow(r, idx->probes[static_cast<std::size_t>(c.binIndex)], c.attack);
    const auto parts = core::ref::split(win.pcm, kFs);
    const auto refPcm = rendering::renderMaterial(win, parts, kFs, macros, shot->lengthFrames);
    double maxDiff = 0.0;
    for (std::size_t ch = 0; ch < refPcm.size(); ++ch) {
        for (std::size_t i = 0; i < refPcm[ch].size(); ++i) {
            maxDiff = std::max(maxDiff, std::abs(refPcm[ch][i] - shot->pcm[ch][i]));
        }
    }
    check(maxDiff <= 1e-12, "SP1-14 shot PCM exact parity <= 1e-12 vs P0 renderMaterial");

    // Transfer end-to-end with multi-v1 pool preserves P0 onset, length, relative envelope!
    io::MemorySourceReader tgtR(pcm, kFs, core::Role::Target);
    const auto ta = svc.target(tgtR);
    std::vector<rendering::SourceMaterial> pool;
    for (const auto& cand : idx->candidates) {
        pool.push_back(svc.material(r, *idx, cand, macros));
    }
    const auto rs = rendering::renderResynth(*ta, pool, kFs, 0.7, macros);
    check(rs.ok && rs.status == core::ErrorCode::Ok &&
              static_cast<core::Frame>(rs.pcm[0].size()) == ta->durationFrames &&
              rs.peak <= 0.9501,
          "SP1-14 Transfer regression passes with multi-v1 pool");
}

} // namespace

int main(int argc, char** argv) {
    // Optional comparative benchmark mode: --compare <wav>
    if (argc == 3 && std::string_view(argv[1]) == "--compare") {
        using Clock = std::chrono::steady_clock;
        for (auto ver : {analysis::SelectionVersion::LegacyV0, analysis::SelectionVersion::MultiV1}) {
            std::cout << "=== selection=" << analysis::selectionVersionString(ver) << " ===\n";
            for (int run = 0; run < 3; ++run) {
                app::PreparationService svc;
                const auto tOpen0 = Clock::now();
                io::WavSourceReader reader(argv[2], core::Role::Source);
                const auto tOpen1 = Clock::now();
                for (int warm = 0; warm < 2; ++warm) {
                    const auto t0 = Clock::now();
                    auto idx = svc.scan(reader, {12, 50.0, ver});
                    const auto tIdx = Clock::now();
                    auto kit = app::buildActiveKit(reader, *idx, {}, 42, 0, nullptr, false, {}, {}, nullptr, &svc);
                    const auto tKit = Clock::now();
                    for (const auto& c : idx->candidates) {
                        (void)svc.prepare(reader, *idx, c, {});
                    }
                    const auto tAll = Clock::now();
                    auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
                    std::cout << "run=" << run << " warm=" << warm
                              << " openMs=" << (warm == 0 ? ms(tOpen0, tOpen1) : 0.0)
                              << " scanMs=" << idx->scanMs
                              << " selectMs=" << idx->selectMs
                              << " measureMs=" << idx->measureMs
                              << " idxTotalMs=" << ms(t0, tIdx)
                              << " kitMs=" << ms(tIdx, tKit)
                              << " allPrepMs=" << ms(t0, tAll)
                              << " cands=" << idx->candidates.size()
                              << " nearDup=" << idx->nearDuplicateCount
                              << " baseScans=" << svc.stats.baseScans
                              << " featMeasures=" << svc.stats.featureMeasures
                              << " featHits=" << svc.stats.featureHits
                              << " bytes=" << svc.stats.bytes
                              << " extraMem=" << idx->extraMemoryBytes << "\n";
                }
            }
        }
        return 0;
    }

    struct TestEntry { const char* id; void (*fn)(); };
    const TestEntry tests[] = {
        {"SP1-01", testSP1_01_LegacyParity},
        {"SP1-02", testSP1_02_BlockInvariance},
        {"SP1-03", testSP1_03_EdgeBounds},
        {"SP1-04", testSP1_04_TransitionsVsGainControl},
        {"SP1-05", testSP1_05_FourMaterialSegments},
        {"SP1-06", testSP1_06_LowResolutionAndSampleRates},
        {"SP1-07", testSP1_07_StereoCorrelation},
        {"SP1-08", testSP1_08_DiversityAndDuplicateRate},
        {"SP1-09", testSP1_09_BudgetsAnd600s},
        {"SP1-10", testSP1_10_RoleAffinityAndReplacement},
        {"SP1-11", testSP1_11_SensitivityCacheReuse},
        {"SP1-12", testSP1_12_SessionsAndLocks},
        {"SP1-13", testSP1_13_ShortReadAndCancel},
        {"SP1-14", testSP1_14_ShotParityAndTransfer},
    };
    int failed = 0;
    for (const auto& t : tests) {
        try {
            t.fn();
            std::cout << t.id << " PASS\n";
        } catch (const std::exception& e) {
            ++failed;
            std::cerr << t.id << " FAIL: " << e.what() << "\n";
        }
    }
    return failed ? 1 : 0;
}
