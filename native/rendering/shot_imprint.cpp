#include "shot_imprint.hpp"
#include "erb_stft.hpp"
#include "sha256.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <sstream>
#include <unordered_set>

namespace d2::rendering {
namespace {

constexpr double pi = detail::kPi;
constexpr int kStftSize = detail::kStftSize;
constexpr int kStftHop = detail::kStftHop;
constexpr int kStftBins = detail::kStftBins;
constexpr int kErbBands = detail::kErbBands;
constexpr double kFloorPower = 1e-12;
constexpr double kProtectMs = 5.0;
constexpr double kRampMs = 10.0;

double medianOf(std::vector<double> vals) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    const std::size_t n = vals.size();
    return (n % 2 == 1) ? vals[n / 2] : 0.5 * (vals[n / 2 - 1] + vals[n / 2]);
}

double activeRms100ms(const drum::Channels& chs, int fs, int lead) noexcept {
    if (chs.empty() || chs[0].empty() || fs <= 0) return 0.0;
    const int len = static_cast<int>(chs[0].size());
    const int from = std::clamp(lead, 0, len);
    const int to = std::min(len, from + fs / 10);
    if (to <= from) return 0.0;
    double sum = 0.0;
    for (const auto& ch : chs) {
        for (int i = from; i < to; ++i) {
            const double v = ch[static_cast<std::size_t>(i)];
            sum += v * v;
        }
    }
    return std::sqrt(sum / static_cast<double>(chs.size() * static_cast<std::size_t>(to - from)));
}

double pcmPeak(const drum::Channels& chs) noexcept {
    double p = 0.0;
    for (const auto& ch : chs) {
        for (double v : ch) p = std::max(p, std::abs(v));
    }
    return p;
}

double windowPeak(const drum::Channels& chs, int from, int to) noexcept {
    if (chs.empty() || chs[0].empty()) return 0.0;
    const int n = static_cast<int>(chs[0].size());
    const int a = std::clamp(from, 0, n);
    const int b = std::clamp(to, a, n);
    double p = 0.0;
    for (const auto& ch : chs) {
        for (int i = a; i < b; ++i) p = std::max(p, std::abs(ch[static_cast<std::size_t>(i)]));
    }
    return p;
}

double rmsRange(const drum::Channels& chs, int from, int to) noexcept {
    if (chs.empty() || chs[0].empty()) return 0.0;
    const int n = static_cast<int>(chs[0].size());
    const int a = std::clamp(from, 0, n);
    const int b = std::clamp(to, a, n);
    if (b <= a) return 0.0;
    double sq = 0.0;
    for (const auto& ch : chs) {
        for (int i = a; i < b; ++i) {
            const double v = ch[static_cast<std::size_t>(i)];
            sq += v * v;
        }
    }
    return std::sqrt(sq / static_cast<double>(chs.size() * static_cast<std::size_t>(b - a)));
}

bool rangesOverlap(core::Frame a0, core::Frame a1, core::Frame b0, core::Frame b1) noexcept {
    return a0 < b1 && b0 < a1;
}

// Compute clean non-overlapping donor range using P1 impactFrame + strongAttackBins + observedMs (SOUND-P5 §2.5).
std::optional<ImprintRange> computeCleanDonorRange(const analysis::SourceIndex& idx,
                                                   const analysis::CandidateEntry& c,
                                                   const analysis::BaseSourceScan* baseScan,
                                                   bool skipInitialAttackPeak) {
    const int fs = idx.engineHz;
    if (fs <= 0 || idx.engineFrames <= 0) return std::nullopt;
    const core::Frame minLen = static_cast<core::Frame>(std::llround(fs * 0.028)); // >= 28ms
    const core::Frame maxLen = static_cast<core::Frame>(std::llround(fs * 0.260)); // <= 260ms
    const core::Frame attackSkip =
        (skipInitialAttackPeak && c.attack) ? static_cast<core::Frame>(std::llround(fs * 0.008)) : 0;

    core::Frame start = std::clamp(c.impactFrame + attackSkip, core::Frame{0}, idx.engineFrames);
    core::Frame end = std::min(idx.engineFrames, start + maxLen);

    if (c.sourceFeatures.hasDetailedFeatures && c.sourceFeatures.observedMs > 10.0f) {
        const core::Frame obsEnd =
            c.impactFrame + static_cast<core::Frame>(std::llround(c.sourceFeatures.observedMs * fs / 1000.0));
        end = std::min(end, std::max(start, obsEnd));
    }

    // Truncate cleanly before next strong attack bin (minus 6ms guard) so second events don't leak in!
    if (baseScan && !baseScan->strongAttackBins.empty()) {
        const core::Frame binStep = std::max<core::Frame>(1, fs / 100); // 10ms bins
        const core::Frame guardBefore = static_cast<core::Frame>(std::llround(fs * 0.006));
        const core::Frame minAfterStart = start + static_cast<core::Frame>(std::llround(fs * 0.012));
        for (int b : baseScan->strongAttackBins) {
            const core::Frame atkFrame = static_cast<core::Frame>(b) * binStep;
            if (atkFrame > minAfterStart) {
                end = std::min(end, std::max(start, atkFrame - guardBefore));
                break;
            }
        }
    }

    if (end - start < minLen) {
        // Retry without attack skip if candidate is short but still clean
        if (attackSkip > 0) {
            start = std::clamp(c.impactFrame, core::Frame{0}, idx.engineFrames);
            if (end - start < minLen) return std::nullopt;
        } else {
            return std::nullopt;
        }
    }

    ImprintRange r;
    r.candidateId = c.id;
    r.first = start;
    r.end = end;
    r.sourceFirst = idx.firstSourceFrame + start;
    r.sourceEnd = idx.firstSourceFrame + end;
    return r;
}

drum::Channels readCleanRangePcm(const io::SourceReader& reader, const ImprintRange& r) {
    if (!r.valid()) return {};
    const auto& inf = reader.info();
    const core::Frame clampedFirst = std::clamp(r.first, core::Frame{0}, inf.engineFrames);
    const core::Frame clampedEnd = std::clamp(r.end, clampedFirst, inf.engineFrames);
    const core::Frame len = clampedEnd - clampedFirst;
    if (len <= 0) return {};
    const int chs = std::clamp(inf.channels, 1, 2);
    drum::Channels pcm(static_cast<std::size_t>(chs), drum::Signal(static_cast<std::size_t>(len), 0.0));
    const core::Frame got = reader.read(clampedFirst, len, pcm, 0);
    if (got <= 0) return {};
    if (got < len) {
        for (auto& ch : pcm) ch.resize(static_cast<std::size_t>(got));
    }
    if (pcmPeak(pcm) <= 1e-8) return {};
    return pcm;
}

// Smooth 32-ERB energy map over 2-3 ERB bins & 1-2 time frames (SOUND-P5 §3.1).
std::vector<std::array<double, kErbBands>> smoothErbMap(
    const std::vector<std::array<double, kErbBands>>& raw) {
    const int numFrames = static_cast<int>(raw.size());
    std::vector<std::array<double, kErbBands>> out(static_cast<std::size_t>(numFrames));
    for (int f = 0; f < numFrames; ++f) {
        for (int b = 0; b < kErbBands; ++b) {
            double acc = 0.0, wSum = 0.0;
            for (int df = -1; df <= 1; ++df) {
                const int ff = f + df;
                if (ff < 0 || ff >= numFrames) continue;
                const double wt = (df == 0) ? 0.50 : 0.25;
                for (int db = -1; db <= 1; ++db) {
                    const int bb = b + db;
                    if (bb < 0 || bb >= kErbBands) continue;
                    const double wb = (db == 0) ? 0.50 : 0.25;
                    acc += wt * wb * raw[static_cast<std::size_t>(ff)][static_cast<std::size_t>(bb)];
                    wSum += wt * wb;
                }
            }
            out[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)] = (wSum > 0.0) ? (acc / wSum) : 0.0;
        }
    }
    return out;
}

// Compute per-band role & frequency-edge envelope weight (bypass < 180 Hz, ramp 180..300 Hz).
double roleEnvelopeWeight(int roleIndex, double hz) noexcept {
    if (hz < 180.0) return 0.0;
    const double lowRamp = std::clamp((hz - 180.0) / 120.0, 0.0, 1.0); // 180..300 Hz smooth ramp
    if (roleIndex == 0) {
        // Kick: emphasize short mid resonance/vowel (300..2800 Hz), gently taper extreme highs
        const double hiTaper = (hz > 3500.0) ? std::clamp(1.0 - (hz - 3500.0) / 5500.0, 0.35, 1.0) : 1.0;
        return lowRamp * hiTaper;
    }
    if (roleIndex == 1) {
        // Snare: full mid-to-high movement
        return lowRamp;
    }
    if (roleIndex == 2) {
        // Hat: crisp high-band contour, NEVER attach new low energy (< 600 Hz bypassed)
        if (hz < 600.0) return 0.0;
        return std::clamp((hz - 600.0) / 600.0, 0.0, 1.0);
    }
    // Texture: balanced 300..12kHz movement
    return lowRamp;
}

// Compute time window index for P5.3 goal: 0=[5..25ms), 1=[25..80ms), 2=[80ms..), -1=outside/protected.
int gapWindowIndex(double msFromImpact) noexcept {
    if (msFromImpact < 5.0) return -1;
    if (msFromImpact < 25.0) return 0;
    if (msFromImpact < 80.0) return 1;
    return 2;
}

// Evaluate mean 32-ERB log-dB envelope (with level and linear tilt removed) for common kit envelope.
bool computeDetrendedBandDb(const drum::Channels& pcm, int fs, std::array<double, kErbBands>& outDb,
                            std::array<bool, kErbBands>& outValid, core::CancelToken* cancel) {
    outDb.fill(0.0);
    outValid.fill(false);
    if (pcm.empty() || pcm[0].empty()) return false;
    const auto stft = detail::forwardStft(pcm, kStftSize, cancel);
    const auto& erbMap = detail::cachedErbMap(fs);
    const auto eMap = detail::computeErbEnergyMap(stft, erbMap);

    std::array<double, kErbBands> meanPow{};
    double maxPow = 0.0;
    int validFrames = 0;
    for (int f = 0; f < stft.numFrames; ++f) {
        const double center = static_cast<double>(f * kStftHop - stft.pad + kStftSize / 2);
        if (center < 0.0 || center >= static_cast<double>(stft.outLen)) continue;
        ++validFrames;
        for (int b = 0; b < kErbBands; ++b) {
            meanPow[static_cast<std::size_t>(b)] += eMap[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)];
        }
    }
    if (validFrames == 0) return false;
    for (int b = 0; b < kErbBands; ++b) {
        meanPow[static_cast<std::size_t>(b)] /= static_cast<double>(validFrames);
        maxPow = std::max(maxPow, meanPow[static_cast<std::size_t>(b)]);
    }
    if (maxPow <= kFloorPower) return false;
    const double floorP = std::max(kFloorPower, maxPow * 1e-4);

    // Collect valid bands in [300 Hz .. 8 kHz] and fit linear mean + slope to remove level & broad tilt!
    double sumX = 0.0, sumY = 0.0, sumXX = 0.0, sumXY = 0.0;
    int cnt = 0;
    std::array<double, kErbBands> rawDb{};
    for (int b = 0; b < kErbBands; ++b) {
        const double hz = erbMap.bandCenterHz[static_cast<std::size_t>(b)];
        if (hz < 300.0 || hz > 8000.0) continue;
        if (meanPow[static_cast<std::size_t>(b)] <= floorP) continue;
        const double db = 10.0 * std::log10(meanPow[static_cast<std::size_t>(b)]);
        rawDb[static_cast<std::size_t>(b)] = db;
        outValid[static_cast<std::size_t>(b)] = true;
        const double x = static_cast<double>(b);
        sumX += x;
        sumY += db;
        sumXX += x * x;
        sumXY += x * db;
        ++cnt;
    }
    if (cnt < 4) return false;
    const double mx = sumX / static_cast<double>(cnt);
    const double my = sumY / static_cast<double>(cnt);
    const double denom = sumXX - static_cast<double>(cnt) * mx * mx;
    const double slope = (std::abs(denom) > 1e-9) ? ((sumXY - static_cast<double>(cnt) * mx * my) / denom) : 0.0;
    for (int b = 0; b < kErbBands; ++b) {
        if (!outValid[static_cast<std::size_t>(b)]) continue;
        outDb[static_cast<std::size_t>(b)] = rawDb[static_cast<std::size_t>(b)] - (my + slope * (static_cast<double>(b) - mx));
    }
    return true;
}

// Compute time-varying ERB envelope transfer output (P5.2 core) without mutating `inputPcm`.
struct EnvelopeTransferResult {
    drum::Channels pcm;
    std::vector<std::array<double, kErbBands>> postSmoothEnergy;
    bool applied = false;
};

EnvelopeTransferResult runEnvelopeTransfer(const drum::Channels& inputPcm, int fs, int lead,
                                           int roleIndex, const drum::Channels* donorPcm,
                                           const CommonKitEnvelope* commonEnv, double m,
                                           bool useCommonTerm, core::CancelToken* cancel,
                                           ImprintVersion version = ImprintVersion::ImprintV1) {
    EnvelopeTransferResult res;
    res.pcm = inputPcm;
    if (inputPcm.empty() || inputPcm[0].empty() || m <= 1e-9) return res;

    const int chs = static_cast<int>(inputPcm.size());
    const int outLen = static_cast<int>(inputPcm[0].size());
    const int protectFrames = static_cast<int>(std::llround(kProtectMs * fs / 1000.0));
    if (outLen <= lead + protectFrames + 8) return res;

    const auto& erbMap = detail::cachedErbMap(fs);
    auto stftA = detail::forwardStft(inputPcm, kStftSize, cancel);
    const auto rawEA = detail::computeErbEnergyMap(stftA, erbMap);
    const auto smoothA = smoothErbMap(rawEA);
    res.postSmoothEnergy = smoothA;

    const bool hasB = (donorPcm && !donorPcm->empty() && !(*donorPcm)[0].empty());
    const bool hasCommon = (useCommonTerm && commonEnv && commonEnv->distinctCount >= 3);
    if (!hasB && !hasCommon) return res;

    std::vector<std::array<double, kErbBands>> smoothB;
    int bValidStartF = 0;
    int bValidEndF = 0;
    double bDurMs = 0.0;
    double bGlobalMax = 0.0;
    if (hasB) {
        const auto stftB = detail::forwardStft(*donorPcm, kStftSize, cancel);
        const auto rawEB = detail::computeErbEnergyMap(stftB, erbMap);
        smoothB = smoothErbMap(rawEB);
        bDurMs = 1000.0 * static_cast<double>((*donorPcm)[0].size()) / static_cast<double>(fs);
        bValidStartF = std::clamp(stftB.pad / kStftHop, 0, std::max(0, stftB.numFrames - 1));
        bValidEndF = std::clamp((stftB.pad + stftB.outLen - 1) / kStftHop, bValidStartF,
                                std::max(0, stftB.numFrames - 1));
        for (int f = bValidStartF; f <= bValidEndF; ++f) {
            for (int b = 0; b < kErbBands; ++b) {
                bGlobalMax = std::max(bGlobalMax, smoothB[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)]);
            }
        }
    }

    double aGlobalMax = 0.0;
    for (int f = 0; f < stftA.numFrames; ++f) {
        for (int b = 0; b < kErbBands; ++b) {
            aGlobalMax = std::max(aGlobalMax, smoothA[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)]);
        }
    }
    if (aGlobalMax <= kFloorPower) return res;
    const double aFloor = std::max(kFloorPower, aGlobalMax * 1e-5);
    const double bFloor = std::max(kFloorPower, bGlobalMax * 1e-5);

    const double activeDurMs = std::max(10.0, 1000.0 * static_cast<double>(outLen - lead) / static_cast<double>(fs) - kProtectMs);
    bool anyGainChanged = false;

    for (int f = 0; f < stftA.numFrames; ++f) {
        if (cancel && (f & 15) == 0) cancel->throwIfCancelled();
        const double centerSample = static_cast<double>(f * kStftHop - stftA.pad + kStftSize / 2);
        const double msFromImpact = 1000.0 * (centerSample - static_cast<double>(lead)) / static_cast<double>(fs);
        if (msFromImpact < 0.0 || centerSample >= static_cast<double>(outLen)) continue;

        const double postMs = std::max(0.0, msFromImpact - kProtectMs);
        const double progA = std::clamp(postMs / activeDurMs, 0.0, 1.0);

        // Interpolate B envelope along its valid duration; taper if B is shorter than A's active region!
        std::array<double, kErbBands> eB{};
        double bTimeConf = 0.0;
        if (hasB && bGlobalMax > kFloorPower && bValidEndF >= bValidStartF) {
            const double uB = static_cast<double>(bValidStartF) +
                              progA * static_cast<double>(bValidEndF - bValidStartF);
            const int f0 = std::clamp(static_cast<int>(std::floor(uB)), bValidStartF, bValidEndF);
            const int f1 = std::min(bValidEndF, f0 + 1);
            const double frac = std::clamp(uB - static_cast<double>(f0), 0.0, 1.0);
            for (int b = 0; b < kErbBands; ++b) {
                eB[static_cast<std::size_t>(b)] =
                    (1.0 - frac) * smoothB[static_cast<std::size_t>(f0)][static_cast<std::size_t>(b)] +
                    frac * smoothB[static_cast<std::size_t>(f1)][static_cast<std::size_t>(b)];
            }
            // If B is shorter than A's elapsed post-attack time, gently taper confidence!
            if (bDurMs >= activeDurMs * 0.65) {
                bTimeConf = 1.0;
            } else {
                const double fadeStart = bDurMs * 0.75;
                const double fadeEnd = std::max(fadeStart + 20.0, bDurMs * 1.25);
                bTimeConf = (postMs <= fadeStart) ? 1.0 : std::clamp((fadeEnd - postMs) / (fadeEnd - fadeStart), 0.0, 1.0);
            }
        }

        // Compute log10(power) and remove level over mutually valid bands (SOUND-P5 §3.2)
        const auto& eA = smoothA[static_cast<std::size_t>(f)];
        std::array<double, kErbBands> logA{};
        std::array<double, kErbBands> logB{};
        std::array<double, kErbBands> bandConf{};
        double meanA = 0.0, meanB = 0.0, wSum = 0.0;
        int mutualCount = 0;

        for (int b = 0; b < kErbBands; ++b) {
            const double hz = erbMap.bandCenterHz[static_cast<std::size_t>(b)];
            const double rw = roleEnvelopeWeight(roleIndex, hz);
            if (rw <= 1e-6) continue;
            const bool aOk = (eA[static_cast<std::size_t>(b)] > aFloor);
            const bool bOk = (hasB && bTimeConf > 1e-4 && eB[static_cast<std::size_t>(b)] > bFloor);
            if (aOk && bOk) {
                logA[static_cast<std::size_t>(b)] = 10.0 * std::log10(eA[static_cast<std::size_t>(b)]);
                logB[static_cast<std::size_t>(b)] = 10.0 * std::log10(eB[static_cast<std::size_t>(b)]);
                // Smooth edge fade near floor for partial overlap!
                const double aEdge = std::clamp((logA[static_cast<std::size_t>(b)] - 10.0 * std::log10(aFloor)) / 12.0, 0.0, 1.0);
                const double bEdge = std::clamp((logB[static_cast<std::size_t>(b)] - 10.0 * std::log10(bFloor)) / 12.0, 0.0, 1.0);
                const double w = rw * aEdge * bEdge;
                bandConf[static_cast<std::size_t>(b)] = w;
                meanA += w * logA[static_cast<std::size_t>(b)];
                meanB += w * logB[static_cast<std::size_t>(b)];
                wSum += w;
                ++mutualCount;
            }
        }
        if (wSum > 1e-6) {
            meanA /= wSum;
            meanB /= wSum;
        }

        std::array<double, kErbBands> bandGainDb{};
        bandGainDb.fill(0.0);
        // SOUND-P5.5 C2: imprint-v2 raises envelope strength above 35% and interpolates common weight 0.25 -> 0.50!
        const bool isV2 = (version == ImprintVersion::ImprintV2);
        const double mEnv = (isV2 && m > 0.35) ? (m + 0.25 * (m - 0.35)) : m;
        const double commonW =
            (isV2 && m > 0.35) ? (0.25 + 0.25 * std::clamp((m - 0.35) / 0.65, 0.0, 1.0)) : 0.25;
        for (int b = 0; b < kErbBands; ++b) {
            const double hz = erbMap.bandCenterHz[static_cast<std::size_t>(b)];
            const double rw = roleEnvelopeWeight(roleIndex, hz);
            if (rw <= 1e-6 || eA[static_cast<std::size_t>(b)] <= aFloor) continue;

            double transferTerm = 0.0;
            double conf = 0.0;
            if (mutualCount >= 2 && bandConf[static_cast<std::size_t>(b)] > 1e-6) {
                const double relA = logA[static_cast<std::size_t>(b)] - meanA;
                const double relB = logB[static_cast<std::size_t>(b)] - meanB;
                transferTerm = 0.75 * (relB - relA);
                conf = bTimeConf * bandConf[static_cast<std::size_t>(b)];
            }
            double commonTerm = 0.0;
            if (hasCommon && commonEnv->valid[static_cast<std::size_t>(b)]) {
                commonTerm = commonW * commonEnv->deltaDb[static_cast<std::size_t>(b)];
                if (conf < 1e-6) conf = rw;
            }
            if (conf <= 1e-6) continue;
            const double gDb = std::clamp(mEnv * conf * std::clamp(transferTerm + commonTerm, -9.0, +6.0), -9.0, +6.0);
            bandGainDb[static_cast<std::size_t>(b)] = gDb;
            if (std::abs(gDb) > 1e-4) anyGainChanged = true;
        }

        // Apply real interpolated gain identically to L & R complex bins (preserves phase & stereo!)
        for (int k = 1; k < kStftBins; ++k) {
            const auto& bw = erbMap.bins[static_cast<std::size_t>(k)];
            if (!bw.active) continue;
            const double gDb = bw.w0 * bandGainDb[static_cast<std::size_t>(bw.b0)] +
                               bw.w1 * bandGainDb[static_cast<std::size_t>(bw.b1)];
            if (std::abs(gDb) <= 1e-6) continue;
            const double gLin = std::pow(10.0, gDb / 20.0);
            stftA.specL[static_cast<std::size_t>(f)][static_cast<std::size_t>(k)] *= gLin;
            if (chs == 2) stftA.specR[static_cast<std::size_t>(f)][static_cast<std::size_t>(k)] *= gLin;
        }
    }

    if (!anyGainChanged) return res;

    const auto synth = detail::inverseStftOverlapAdd(stftA, cancel);
    // Blend delta preserving pre-roll + first 5ms bit-exact, opening over 10ms half-cosine + 3ms tail close!
    const int tailClose = std::max(8, fs * 3 / 1000);
    for (int i = 0; i < outLen; ++i) {
        const double msFromImpact = 1000.0 * static_cast<double>(i - lead) / static_cast<double>(fs);
        if (msFromImpact <= kProtectMs) continue; // EXACT original PCM!
        const double u = std::clamp((msFromImpact - kProtectMs) / kRampMs, 0.0, 1.0);
        double w = 0.5 - 0.5 * std::cos(pi * u);
        const int rem = outLen - 1 - i;
        if (rem < tailClose) {
            w *= 0.5 - 0.5 * std::cos(pi * static_cast<double>(rem) / static_cast<double>(tailClose));
        }
        for (int c = 0; c < chs; ++c) {
            const double orig = inputPcm[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)];
            const double d = synth[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] - orig;
            res.pcm[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] = orig + w * d;
        }
    }

    // Recompute smoothed post-P5.2 ERB map for P5.3 gap analysis
    const auto postStft = detail::forwardStft(res.pcm, kStftSize, cancel);
    res.postSmoothEnergy = smoothErbMap(detail::computeErbEnergyMap(postStft, erbMap));
    res.applied = true;
    return res;
}

// Compute per-frame/band deficit R[f, b] against SOURCE-only RoleGapGoal (SOUND-P5 §4).
struct DeficitMap {
    std::vector<std::array<double, kErbBands>> goal;
    std::vector<std::array<double, kErbBands>> deficit;
    std::array<double, kErbBands> bandDeficitSum{};
    double totalDeficit = 0.0;
    double bandFloor = kFloorPower;
};

DeficitMap computeDeficitMap(const std::vector<std::array<double, kErbBands>>& currMap, int fs,
                             int lead, int outLen, int roleIndex, const RoleGapGoal& roleGoal) {
    DeficitMap dm;
    const int numFrames = static_cast<int>(currMap.size());
    dm.goal.assign(static_cast<std::size_t>(numFrames), {});
    dm.deficit.assign(static_cast<std::size_t>(numFrames), {});
    if (!roleGoal.valid || numFrames == 0) return dm;

    const auto& erbMap = detail::cachedErbMap(fs);
    double maxFrameTotal = 0.0;
    std::vector<double> frameTotals(static_cast<std::size_t>(numFrames), 0.0);
    for (int f = 0; f < numFrames; ++f) {
        double ft = 0.0;
        for (int b = 0; b < kErbBands; ++b) ft += currMap[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)];
        frameTotals[static_cast<std::size_t>(f)] = ft;
        maxFrameTotal = std::max(maxFrameTotal, ft);
    }
    if (maxFrameTotal <= kFloorPower) return dm;
    const double timeFloor = std::max(kFloorPower, maxFrameTotal * 1e-4);
    dm.bandFloor = std::max(kFloorPower, maxFrameTotal * 1e-6);

    for (int f = 0; f < numFrames; ++f) {
        const double centerSample = static_cast<double>(f * kStftHop - kStftSize + kStftSize / 2);
        if (centerSample < 0.0 || centerSample >= static_cast<double>(outLen)) continue;
        const double msFromImpact = 1000.0 * (centerSample - static_cast<double>(lead)) / static_cast<double>(fs);
        const int wIdx = gapWindowIndex(msFromImpact);
        if (wIdx < 0 || !roleGoal.windowValid[static_cast<std::size_t>(wIdx)]) continue;
        // Distinguish silent TIME region from missing BAND: skip silent time frames!
        if (frameTotals[static_cast<std::size_t>(f)] <= timeFloor) continue;

        for (int b = 0; b < kErbBands; ++b) {
            const double hz = erbMap.bandCenterHz[static_cast<std::size_t>(b)];
            if (hz < 180.0) continue; // Low <180Hz handled separately for Kick only!
            if (roleIndex == 2 && hz < 600.0) continue; // Hat never fills low bands
            const double gVal =
                frameTotals[static_cast<std::size_t>(f)] *
                roleGoal.bandShareMedian[static_cast<std::size_t>(wIdx)][static_cast<std::size_t>(b)];
            const double cVal = currMap[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)];
            dm.goal[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)] = gVal;
            if (gVal > dm.bandFloor && cVal < 0.5 * gVal) {
                const double miss = std::max(0.0, gVal - cVal);
                dm.deficit[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)] = miss;
                dm.bandDeficitSum[static_cast<std::size_t>(b)] += miss;
                dm.totalDeficit += miss;
            }
        }
    }
    return dm;
}

// Compute 180 Hz causal low-pass signal for Kick-only low-end check/fill.
drum::Channels lowPass180(const drum::Channels& pcm, int fs) {
    drum::Channels lo = pcm;
    const double alpha = 1.0 - std::exp(-2.0 * pi * 180.0 / static_cast<double>(fs));
    for (auto& ch : lo) {
        double z = 0.0;
        for (double& x : ch) {
            z += alpha * (x - z);
            x = z;
        }
    }
    return lo;
}

// SOUND-P5.5 A2: Separate 40..90 Hz and 90..180 Hz measurement (excluding 40..90 Hz when window < 50ms).
struct LowBandMeasure {
    double share40to90 = 0.0;
    double share90to180 = 0.0;
    double stereoLowPower = 0.0;
    double monoLowPower = 0.0;
    double totalPower = 0.0;
    bool valid40to90 = false;
    bool valid = false;

    double combinedShare() const noexcept {
        return (valid40to90 ? share40to90 : 0.0) + share90to180;
    }
};

LowBandMeasure measureLowBands(const drum::Channels& pcm, int fs, int lead) {
    LowBandMeasure out;
    if (pcm.empty() || pcm[0].empty() || fs <= 0) return out;
    const int n = static_cast<int>(pcm[0].size());
    const int start = std::clamp(lead, 0, n);
    const int avail = n - start;
    const double availMs = 1000.0 * static_cast<double>(avail) / static_cast<double>(fs);
    if (availMs < 35.0) return out;
    out.valid = true;
    out.valid40to90 = (availMs >= 50.0);

    constexpr int kFft = 4096;
    const int useLen = std::min(avail, std::min(kFft, static_cast<int>(std::llround(fs * 0.180))));
    const double binHz = static_cast<double>(fs) / static_cast<double>(kFft);
    const int bins = kFft / 2 + 1;
    std::vector<detail::Complex> buf(kFft);
    double p40 = 0.0, p90 = 0.0, pTot = 0.0;

    for (const auto& ch : pcm) {
        std::fill(buf.begin(), buf.end(), detail::Complex{0.0, 0.0});
        for (int i = 0; i < useLen; ++i) {
            const double w = 0.5 - 0.5 * std::cos(2.0 * pi * static_cast<double>(i) / static_cast<double>(useLen));
            buf[static_cast<std::size_t>(i)] = ch[static_cast<std::size_t>(start + i)] * w;
        }
        detail::fftRadix2(buf, false);
        for (int k = 1; k < bins; ++k) {
            const double hz = static_cast<double>(k) * binHz;
            const double pw = std::norm(buf[static_cast<std::size_t>(k)]);
            pTot += pw;
            if (hz >= 40.0 && hz < 90.0) p40 += pw;
            else if (hz >= 90.0 && hz <= 180.0) p90 += pw;
        }
    }

    // Mono-summed low power check (catches L/R antiphase cancellation on low fill!)
    std::fill(buf.begin(), buf.end(), detail::Complex{0.0, 0.0});
    const double invCh = 1.0 / static_cast<double>(pcm.size());
    for (int i = 0; i < useLen; ++i) {
        const double w = 0.5 - 0.5 * std::cos(2.0 * pi * static_cast<double>(i) / static_cast<double>(useLen));
        double sum = 0.0;
        for (const auto& ch : pcm) sum += ch[static_cast<std::size_t>(start + i)];
        buf[static_cast<std::size_t>(i)] = (sum * invCh) * w;
    }
    detail::fftRadix2(buf, false);
    double pMonoLo = 0.0;
    for (int k = 1; k < bins; ++k) {
        const double hz = static_cast<double>(k) * binHz;
        if ((out.valid40to90 && hz >= 40.0 && hz < 90.0) || (hz >= 90.0 && hz <= 180.0)) {
            pMonoLo += std::norm(buf[static_cast<std::size_t>(k)]);
        }
    }

    out.totalPower = pTot;
    out.stereoLowPower = (out.valid40to90 ? p40 : 0.0) + p90;
    out.monoLowPower = pMonoLo;
    if (pTot > kFloorPower) {
        out.share40to90 = out.valid40to90 ? (p40 / pTot) : 0.0;
        out.share90to180 = p90 / pTot;
    }
    return out;
}

} // namespace

std::string computeImprintFingerprint(const std::string& sourceFingerprint,
                                      core::Frame firstSourceFrame, core::Frame endSourceFrame,
                                      int engineHz, const ImprintPlan& plan,
                                      const CommonKitEnvelope* commonEnv, bool bodyLocked) {
    std::ostringstream os;
    os << plan.imprintVersion << "|" << sourceFingerprint << "|" << firstSourceFrame << ":"
       << endSourceFrame << "|" << engineHz << "|bl" << (bodyLocked ? 1 : 0) << "|";
    if (plan.envelopeDonor.has_value()) {
        os << "env:" << plan.envelopeDonor->candidateId << ":" << plan.envelopeDonor->first << ":"
           << plan.envelopeDonor->end << "|";
    } else {
        os << "env:none|";
    }
    if (plan.fillDonor.has_value()) {
        os << "fill:" << plan.fillDonor->candidateId << ":" << plan.fillDonor->first << ":"
           << plan.fillDonor->end << "|";
    } else {
        os << "fill:none|";
    }
    if (plan.lowDonor.has_value()) {
        os << "low:" << plan.lowDonor->candidateId << ":" << plan.lowDonor->first << ":"
           << plan.lowDonor->end << "|";
    } else {
        os << "low:none|";
    }
    if (commonEnv && commonEnv->distinctCount >= 3) {
        os << "comm:" << commonEnv->version << ":" << commonEnv->fingerprint;
    } else {
        os << "comm:none";
    }
    return core::Sha256::hashString(os.str());
}

CommonKitEnvelope computeCommonKitEnvelope(const io::SourceReader& reader,
                                           const analysis::SourceIndex& idx,
                                           const analysis::BaseSourceScan* baseScan,
                                           core::CancelToken* cancel) {
    CommonKitEnvelope out;
    if (idx.candidates.size() < 3 || idx.engineHz <= 0) return out;

    // Deterministically rank SOURCE base candidates independent of active kit or TARGET!
    std::vector<std::size_t> order(idx.candidates.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        const auto qa = static_cast<std::int64_t>(std::llround(idx.candidates[a].selectionUtility * 1e6));
        const auto qb = static_cast<std::int64_t>(std::llround(idx.candidates[b].selectionUtility * 1e6));
        if (qa != qb) return qa > qb;
        return idx.candidates[a].id < idx.candidates[b].id;
    });

    const core::Frame minSep = static_cast<core::Frame>(std::llround(idx.engineHz * 0.120)); // 120ms apart
    std::vector<core::Frame> pickedImpacts;
    std::array<std::vector<double>, kErbBands> perBandObs{};

    for (std::size_t ci : order) {
        if (cancel) cancel->throwIfCancelled();
        if (out.distinctCount >= 6) break;
        const auto& c = idx.candidates[ci];
        if (c.sourceFeatures.hasDetailedFeatures && c.sourceFeatures.nearDuplicate) continue;
        bool tooClose = false;
        for (core::Frame pf : pickedImpacts) {
            if (std::abs(c.impactFrame - pf) < minSep) {
                tooClose = true;
                break;
            }
        }
        if (tooClose) continue;
        auto rng = computeCleanDonorRange(idx, c, baseScan, true);
        if (!rng.has_value()) continue;
        auto pcm = readCleanRangePcm(reader, *rng);
        if (pcm.empty()) continue;

        std::array<double, kErbBands> db{};
        std::array<bool, kErbBands> valid{};
        if (!computeDetrendedBandDb(pcm, idx.engineHz, db, valid, cancel)) continue;

        pickedImpacts.push_back(c.impactFrame);
        out.sourceCandidateIds.push_back(c.id);
        ++out.distinctCount;
        for (int b = 0; b < kErbBands; ++b) {
            if (valid[static_cast<std::size_t>(b)]) {
                perBandObs[static_cast<std::size_t>(b)].push_back(db[static_cast<std::size_t>(b)]);
            }
        }
    }

    if (out.distinctCount < 3) {
        out.sourceCandidateIds.clear();
        out.distinctCount = 0;
        return out;
    }

    std::ostringstream fp;
    fp << out.version << "|" << idx.contentFingerprint << "|";
    for (const auto& cid : out.sourceCandidateIds) fp << cid << ",";

    for (int b = 0; b < kErbBands; ++b) {
        const auto& obs = perBandObs[static_cast<std::size_t>(b)];
        if (obs.size() < 3) continue; // Each band requires >= 3 valid observations!
        const double med = medianOf(obs);
        std::vector<double> absDev;
        absDev.reserve(obs.size());
        for (double v : obs) absDev.push_back(std::abs(v - med));
        const double mad = medianOf(absDev);
        // Low commonality (high spread across regions) -> weak common effect!
        const double commonality = std::clamp(1.0 - mad / 8.0, 0.15, 1.0);
        out.deltaDb[static_cast<std::size_t>(b)] = std::clamp(med * commonality, -1.5, +1.5);
        out.valid[static_cast<std::size_t>(b)] = true;
    }
    out.fingerprint = core::Sha256::hashString(fp.str());
    return out;
}

RoleGapGoal computeRoleGapGoal(const io::SourceReader& reader, const analysis::SourceIndex& idx,
                               int roleIndex, const analysis::BaseSourceScan* baseScan,
                               core::CancelToken* cancel) {
    RoleGapGoal goal;
    goal.roleIndex = roleIndex;
    if (idx.candidates.size() < 2 || idx.engineHz <= 0) return goal;

    // Sort candidates by role affinity descending (tie-break by ID), picking up to 3 temporally separated regions.
    std::vector<std::size_t> order(idx.candidates.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        const auto& ca = idx.candidates[a];
        const auto& cb = idx.candidates[b];
        const double aa = ca.sourceFeatures.hasDetailedFeatures
                              ? static_cast<double>(ca.sourceFeatures.affinity[static_cast<std::size_t>(roleIndex)])
                              : ca.score;
        const double ab = cb.sourceFeatures.hasDetailedFeatures
                              ? static_cast<double>(cb.sourceFeatures.affinity[static_cast<std::size_t>(roleIndex)])
                              : cb.score;
        const auto qa = static_cast<std::int64_t>(std::llround(aa * 1e6));
        const auto qb = static_cast<std::int64_t>(std::llround(ab * 1e6));
        if (qa != qb) return qa > qb;
        return ca.id < cb.id;
    });

    const int fs = idx.engineHz;
    const auto& erbMap = detail::cachedErbMap(fs);
    const core::Frame minSep = static_cast<core::Frame>(std::llround(fs * 0.080));
    std::vector<core::Frame> pickedImpacts;

    std::array<std::array<std::vector<double>, kErbBands>, 3> winBandShares{};
    std::array<int, 3> winCounts{};
    std::vector<double> low40Obs, low90Obs;

    for (std::size_t ci : order) {
        if (cancel) cancel->throwIfCancelled();
        if (goal.referenceCandidateIds.size() >= 3) break;
        const auto& c = idx.candidates[ci];
        bool tooClose = false;
        for (core::Frame pf : pickedImpacts) {
            if (std::abs(c.impactFrame - pf) < minSep) {
                tooClose = true;
                break;
            }
        }
        if (tooClose) continue;
        auto rng = computeCleanDonorRange(idx, c, baseScan, false);
        if (!rng.has_value()) continue;
        auto pcm = readCleanRangePcm(reader, *rng);
        if (pcm.empty()) continue;

        // Normalize by center-region RMS (5..80ms) before aggregating band shares!
        const int r0 = static_cast<int>(std::llround(fs * 0.005));
        const int r1 = std::min<int>(static_cast<int>(pcm[0].size()), static_cast<int>(std::llround(fs * 0.080)));
        const double cRms = rmsRange(pcm, r0, r1);
        if (cRms <= 1e-6) continue;
        const double invRms = 1.0 / cRms;
        for (auto& ch : pcm) for (double& v : ch) v *= invRms;

        const auto stft = detail::forwardStft(pcm, kStftSize, cancel);
        const auto eMap = detail::computeErbEnergyMap(stft, erbMap);

        std::array<std::array<double, kErbBands>, 3> winAcc{};
        std::array<double, 3> winTot{};
        std::array<int, 3> winFrames{};
        for (int f = 0; f < stft.numFrames; ++f) {
            const double center = static_cast<double>(f * kStftHop - stft.pad + kStftSize / 2);
            if (center < 0.0 || center >= static_cast<double>(stft.outLen)) continue;
            const double ms = 1000.0 * center / static_cast<double>(fs);
            const int wi = gapWindowIndex(ms);
            if (wi < 0) continue;
            ++winFrames[static_cast<std::size_t>(wi)];
            for (int b = 0; b < kErbBands; ++b) {
                const double e = eMap[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)];
                winAcc[static_cast<std::size_t>(wi)][static_cast<std::size_t>(b)] += e;
                winTot[static_cast<std::size_t>(wi)] += e;
            }
        }

        bool contributedAny = false;
        for (int wi = 0; wi < 3; ++wi) {
            if (winFrames[static_cast<std::size_t>(wi)] > 0 && winTot[static_cast<std::size_t>(wi)] > kFloorPower) {
                const double invT = 1.0 / winTot[static_cast<std::size_t>(wi)];
                for (int b = 0; b < kErbBands; ++b) {
                    winBandShares[static_cast<std::size_t>(wi)][static_cast<std::size_t>(b)].push_back(
                        winAcc[static_cast<std::size_t>(wi)][static_cast<std::size_t>(b)] * invT);
                }
                ++winCounts[static_cast<std::size_t>(wi)];
                contributedAny = true;
            }
        }
        if (!contributedAny) continue;

        pickedImpacts.push_back(c.impactFrame);
        goal.referenceCandidateIds.push_back(c.id);
        if (roleIndex == 0 && c.sourceFeatures.hasDetailedFeatures) {
            low40Obs.push_back(static_cast<double>(c.sourceFeatures.low40to90));
            low90Obs.push_back(static_cast<double>(c.sourceFeatures.low90to180));
        }
    }

    if (goal.referenceCandidateIds.size() < 2) {
        goal.referenceCandidateIds.clear();
        goal.valid = false;
        return goal;
    }

    for (int wi = 0; wi < 3; ++wi) {
        if (winCounts[static_cast<std::size_t>(wi)] >= 2) {
            goal.windowValid[static_cast<std::size_t>(wi)] = true;
            for (int b = 0; b < kErbBands; ++b) {
                goal.bandShareMedian[static_cast<std::size_t>(wi)][static_cast<std::size_t>(b)] =
                    medianOf(winBandShares[static_cast<std::size_t>(wi)][static_cast<std::size_t>(b)]);
            }
            goal.valid = true;
        }
    }
    if (roleIndex == 0 && low40Obs.size() >= 2) {
        goal.lowShareMedian[0] = medianOf(low40Obs);
        goal.lowShareMedian[1] = medianOf(low90Obs);
        goal.lowValid = (goal.lowShareMedian[0] + goal.lowShareMedian[1] > 0.08);
    }
    return goal;
}

ImprintPlan planShotImprint(const io::SourceReader& reader, const analysis::SourceIndex& idx,
                            const PreparedShot& preP5Shot, const ShotPlan& shotPlan,
                            const CommonKitEnvelope* commonEnv, const RoleGapGoal* roleGoal,
                            const analysis::BaseSourceScan* baseScan,
                            const std::optional<ImprintRange>& preferredEnvelopeDonor,
                            core::CancelToken* cancel, ImprintVersion version) {
    ImprintPlan plan;
    plan.imprintVersion = std::string(imprintVersionString(version));
    if (commonEnv && commonEnv->distinctCount >= 3) {
        plan.commonCandidateIds = commonEnv->sourceCandidateIds;
    }
    if (preP5Shot.pcm.empty() || preP5Shot.pcm[0].empty() || preP5Shot.peak <= 1e-8 ||
        idx.candidates.size() <= 1) {
        plan.omittedReason = "insufficient_source_material";
        plan.imprintFingerprint = computeImprintFingerprint(
            idx.contentFingerprint, idx.firstSourceFrame, idx.endSourceFrame, idx.engineHz, plan,
            commonEnv, shotPlan.bodyLocked);
        return plan;
    }

    const int fs = idx.engineHz;
    const int roleIndex = shotPlan.roleIndex;

    // 1. Collect excluded intervals from P2 Body/Attack/Texture/Tail (or single shot valid range) (SOUND-P5 §2.1).
    std::vector<std::pair<core::Frame, core::Frame>> excludedIntervals;
    std::unordered_set<std::string> excludedIds;
    if (!shotPlan.bodyId.empty()) excludedIds.insert(shotPlan.bodyId);
    if (!preP5Shot.candidateId.empty()) excludedIds.insert(preP5Shot.candidateId);
    for (const auto& optL : shotPlan.layers) {
        if (!optL.has_value()) continue;
        excludedIds.insert(optL->candidateId);
        if (optL->end > optL->first) excludedIntervals.push_back({optL->first, optL->end});
    }
    if (excludedIntervals.empty()) {
        const core::Frame f0 = std::max<core::Frame>(0, preP5Shot.impactFrame - preP5Shot.leadFrames);
        const core::Frame f1 = std::min<core::Frame>(idx.engineFrames,
                                                     preP5Shot.impactFrame + std::max(0, preP5Shot.lengthFrames - preP5Shot.leadFrames));
        if (f1 > f0) excludedIntervals.push_back({f0, f1});
    }

    auto isCleanIndependent = [&](const analysis::CandidateEntry& c, const ImprintRange& r) -> bool {
        if (excludedIds.contains(c.id)) return false;
        for (const auto& [e0, e1] : excludedIntervals) {
            if (rangesOverlap(r.first, r.end, e0, e1)) return false;
        }
        return true;
    };

    // Find current body's source features for lightweight scoring
    const analysis::CandidateEntry* bodyCand = nullptr;
    for (const auto& c : idx.candidates) {
        if (c.id == shotPlan.bodyId || c.id == preP5Shot.candidateId) {
            bodyCand = &c;
            break;
        }
    }

    // Build list of clean eligible candidates
    struct Eligible {
        const analysis::CandidateEntry* c = nullptr;
        ImprintRange range;
        double envScore = 0.0;
        double fillScore = 0.0;
    };
    std::vector<Eligible> pool;
    for (const auto& c : idx.candidates) {
        auto rng = computeCleanDonorRange(idx, c, baseScan, true);
        if (!rng.has_value()) continue;
        if (!isCleanIndependent(c, *rng)) continue;
        pool.push_back({&c, *rng, 0.0, 0.0});
    }

    const auto& erbMap = detail::cachedErbMap(fs);
    const auto stftA = detail::forwardStft(preP5Shot.pcm, kStftSize, cancel);
    const auto smoothA = smoothErbMap(detail::computeErbEnergyMap(stftA, erbMap));

    // Compute normalized mean band profile of A for detailed top-2 envelope verification
    std::array<double, kErbBands> meanA{};
    double maxA = 0.0;
    for (int f = 0; f < stftA.numFrames; ++f) {
        for (int b = 0; b < kErbBands; ++b) {
            meanA[static_cast<std::size_t>(b)] += smoothA[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)];
        }
    }
    for (double v : meanA) maxA = std::max(maxA, v);

    // 2. Select Envelope Donor (preferring shared donor for same-Body surface variants, else lightweight -> top 2 detail!)
    if (preferredEnvelopeDonor.has_value() && preferredEnvelopeDonor->valid()) {
        bool overlaps = false;
        for (const auto& [e0, e1] : excludedIntervals) {
            if (rangesOverlap(preferredEnvelopeDonor->first, preferredEnvelopeDonor->end, e0, e1)) {
                overlaps = true;
                break;
            }
        }
        if (!overlaps && !excludedIds.contains(preferredEnvelopeDonor->candidateId)) {
            plan.envelopeDonor = preferredEnvelopeDonor;
        }
    }

    if (!plan.envelopeDonor.has_value() && !pool.empty()) {
        for (auto& el : pool) {
            const auto& sf = el.c->sourceFeatures;
            double score = 0.0;
            if (sf.hasDetailedFeatures) {
                const double sustainScore = std::clamp(static_cast<double>(sf.evidence[1]) * 0.45 +
                                                           static_cast<double>(sf.evidence[2]) * 0.30 +
                                                           static_cast<double>(sf.evidence[3]) * 0.25,
                                                       0.0, 1.0);
                const double durScore = std::clamp(static_cast<double>(sf.observedMs) / 140.0, 0.0, 1.0);
                const double midFocus = static_cast<double>(sf.bandShare[1] + sf.bandShare[2] + sf.bandShare[3]);
                const double hiFocus = static_cast<double>(sf.bandShare[4] + sf.bandShare[5]);
                double roleBonus = (roleIndex == 2) ? hiFocus : midFocus;
                if (sf.periodicityValid && roleIndex != 2) roleBonus += 0.20 * static_cast<double>(sf.periodicity);

                double diffScore = 0.4;
                double overlapScore = 0.5;
                if (bodyCand && bodyCand->sourceFeatures.hasDetailedFeatures) {
                    double l1 = 0.0;
                    double ov = 0.0;
                    for (std::size_t b = 1; b < 6; ++b) { // 180Hz+ bands
                        const double pa = static_cast<double>(bodyCand->sourceFeatures.bandShare[b]);
                        const double pb = static_cast<double>(sf.bandShare[b]);
                        l1 += std::abs(pa - pb);
                        ov += std::min(pa, pb);
                    }
                    diffScore = std::clamp(0.5 * l1, 0.0, 1.0);
                    overlapScore = std::clamp(ov, 0.0, 1.0);
                }
                // Reward shared band overlap AND distinct contour (avoid identical or completely disjoint!)
                score = 0.30 * sustainScore + 0.20 * durScore + 0.20 * roleBonus +
                        0.30 * (diffScore * (0.35 + 0.65 * overlapScore));
            } else {
                score = 0.35;
            }
            el.envScore = score;
        }

        std::sort(pool.begin(), pool.end(), [](const Eligible& a, const Eligible& b) {
            const auto qa = static_cast<std::int64_t>(std::llround(a.envScore * 1e6));
            const auto qb = static_cast<std::int64_t>(std::llround(b.envScore * 1e6));
            if (qa != qb) return qa > qb;
            return a.c->id < b.c->id;
        });

        // Detailed check on top 2 candidates only (SOUND-P5 §2.4)
        const std::size_t checkCount = std::min<std::size_t>(2, pool.size());
        double bestDetail = -1.0;
        std::optional<ImprintRange> bestRange;
        for (std::size_t k = 0; k < checkCount; ++k) {
            if (cancel) cancel->throwIfCancelled();
            const auto pcmB = readCleanRangePcm(reader, pool[k].range);
            if (pcmB.empty()) continue;
            const auto stftB = detail::forwardStft(pcmB, kStftSize, cancel);
            const auto smoothB = smoothErbMap(detail::computeErbEnergyMap(stftB, erbMap));
            std::array<double, kErbBands> meanB{};
            double maxB = 0.0;
            for (int f = 0; f < stftB.numFrames; ++f) {
                for (int b = 0; b < kErbBands; ++b) {
                    meanB[static_cast<std::size_t>(b)] += smoothB[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)];
                }
            }
            for (double v : meanB) maxB = std::max(maxB, v);
            if (maxB <= kFloorPower || maxA <= kFloorPower) continue;

            // Compute level-removed dB contour L1 difference over mutually valid bands
            double sumA = 0.0, sumB = 0.0;
            int cnt = 0;
            std::array<double, kErbBands> lA{}, lB{};
            std::array<bool, kErbBands> ok{};
            for (int b = 0; b < kErbBands; ++b) {
                const double hz = erbMap.bandCenterHz[static_cast<std::size_t>(b)];
                if (roleEnvelopeWeight(roleIndex, hz) <= 1e-6) continue;
                if (meanA[static_cast<std::size_t>(b)] > maxA * 1e-4 &&
                    meanB[static_cast<std::size_t>(b)] > maxB * 1e-4) {
                    lA[static_cast<std::size_t>(b)] = 10.0 * std::log10(meanA[static_cast<std::size_t>(b)]);
                    lB[static_cast<std::size_t>(b)] = 10.0 * std::log10(meanB[static_cast<std::size_t>(b)]);
                    sumA += lA[static_cast<std::size_t>(b)];
                    sumB += lB[static_cast<std::size_t>(b)];
                    ok[static_cast<std::size_t>(b)] = true;
                    ++cnt;
                }
            }
            if (cnt < 2) continue;
            sumA /= cnt;
            sumB /= cnt;
            double diffDb = 0.0;
            for (int b = 0; b < kErbBands; ++b) {
                if (ok[static_cast<std::size_t>(b)]) {
                    diffDb += std::abs((lB[static_cast<std::size_t>(b)] - sumB) -
                                       (lA[static_cast<std::size_t>(b)] - sumA));
                }
            }
            diffDb /= cnt;
            if (diffDb < 0.25) continue; // Identical contour -> skip
            const double totalDetail = pool[k].envScore + 0.05 * std::min(12.0, diffDb);
            if (totalDetail > bestDetail) {
                bestDetail = totalDetail;
                bestRange = pool[k].range;
            }
        }
        if (bestRange.has_value()) plan.envelopeDonor = bestRange;
    }

    // 3. Select Gap-Fill Donor using fixed reference m = 0.35 post-envelope deficit (SOUND-P5 §2.4 & §4)!
    if (roleGoal && roleGoal->valid && !pool.empty()) {
        drum::Channels envDonorPcm;
        if (plan.envelopeDonor.has_value()) {
            envDonorPcm = readCleanRangePcm(reader, *plan.envelopeDonor);
        }
        const auto refEnv = runEnvelopeTransfer(
            preP5Shot.pcm, fs, preP5Shot.leadFrames, roleIndex,
            envDonorPcm.empty() ? nullptr : &envDonorPcm, commonEnv, 0.35, true, cancel);
        const auto refDef = computeDeficitMap(refEnv.postSmoothEnergy, fs, preP5Shot.leadFrames,
                                              static_cast<int>(preP5Shot.pcm[0].size()), roleIndex, *roleGoal);

        if (refDef.totalDeficit > kFloorPower) {
            // Summarize missing energy into P1's 6 coarse bands for fast lightweight ranking
            std::array<double, 6> defCoarse{};
            for (int b = 0; b < kErbBands; ++b) {
                const double hz = erbMap.bandCenterHz[static_cast<std::size_t>(b)];
                int cb = 5;
                if (hz < 180.0) cb = 0;
                else if (hz < 500.0) cb = 1;
                else if (hz < 1500.0) cb = 2;
                else if (hz < 3500.0) cb = 3;
                else if (hz < 8000.0) cb = 4;
                defCoarse[static_cast<std::size_t>(cb)] += refDef.bandDeficitSum[static_cast<std::size_t>(b)];
            }
            double dcSum = 0.0;
            for (double v : defCoarse) dcSum += v;
            if (dcSum > 0.0) for (double& v : defCoarse) v /= dcSum;

            for (auto& el : pool) {
                const auto& sf = el.c->sourceFeatures;
                double sc = 0.0;
                if (sf.hasDetailedFeatures) {
                    double overlap = 0.0;
                    double leak = 0.0;
                    for (std::size_t cb = 1; cb < 6; ++cb) {
                        const double dShare = static_cast<double>(sf.bandShare[cb]);
                        overlap += std::min(defCoarse[cb], dShare);
                        if (defCoarse[cb] < 0.05) leak += dShare;
                    }
                    const double atkPenalty = (el.c->attack && sf.earlyRatio > 0.65f) ? 0.15 : 0.0;
                    sc = overlap - 0.25 * leak - atkPenalty;
                }
                el.fillScore = sc;
            }

            std::sort(pool.begin(), pool.end(), [](const Eligible& a, const Eligible& b) {
                const auto qa = static_cast<std::int64_t>(std::llround(a.fillScore * 1e6));
                const auto qb = static_cast<std::int64_t>(std::llround(b.fillScore * 1e6));
                if (qa != qb) return qa > qb;
                return a.c->id < b.c->id;
            });

            // Detailed overlap check on top 2 candidates only!
            const std::size_t checkCount = std::min<std::size_t>(2, pool.size());
            double bestOv = 0.0;
            std::optional<ImprintRange> bestFill;
            for (std::size_t k = 0; k < checkCount; ++k) {
                if (cancel) cancel->throwIfCancelled();
                const auto pcmD = readCleanRangePcm(reader, pool[k].range);
                if (pcmD.empty()) continue;
                const auto stftD = detail::forwardStft(pcmD, kStftSize, cancel);
                const auto eD = detail::computeErbEnergyMap(stftD, erbMap);
                std::array<double, kErbBands> dBand{};
                double dTot = 0.0;
                for (int f = 0; f < stftD.numFrames; ++f) {
                    for (int b = 0; b < kErbBands; ++b) {
                        dBand[static_cast<std::size_t>(b)] += eD[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)];
                        dTot += eD[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)];
                    }
                }
                if (dTot <= kFloorPower) continue;
                double ov = 0.0;
                for (int b = 0; b < kErbBands; ++b) {
                    const double defShare = refDef.bandDeficitSum[static_cast<std::size_t>(b)] / refDef.totalDeficit;
                    const double donShare = dBand[static_cast<std::size_t>(b)] / dTot;
                    ov += std::min(defShare, donShare);
                }
                if (ov > 0.05 && ov > bestOv) {
                    bestOv = ov;
                    bestFill = pool[k].range;
                }
            }
            if (bestFill.has_value()) plan.fillDonor = bestFill;
        }
    }

    // 4. SOUND-P5.5 A2: Independent Kick low-end donor selection (NOT dependent on mid/high fillDonor!).
    if (roleIndex == 0 && !shotPlan.bodyLocked && roleGoal && roleGoal->lowValid && !pool.empty()) {
        const auto curLow = measureLowBands(preP5Shot.pcm, fs, preP5Shot.leadFrames);
        const double goal40 = curLow.valid40to90 ? roleGoal->lowShareMedian[0] : 0.0;
        const double goal90 = roleGoal->lowShareMedian[1];
        const double goalLowSum = goal40 + goal90;
        if (!curLow.valid) {
            plan.lowOmittedReason = "low_window_too_short";
        } else if (goalLowSum > 0.12 && curLow.combinedShare() < 0.45 * goalLowSum) {
            const double miss40 = curLow.valid40to90 ? std::max(0.0, goal40 - curLow.share40to90) : 0.0;
            const double miss90 = std::max(0.0, goal90 - curLow.share90to180);
            const double missSum = std::max(1e-6, miss40 + miss90);
            const double w40 = miss40 / missSum;
            const double w90 = miss90 / missSum;

            struct LowCand {
                const analysis::CandidateEntry* c = nullptr;
                ImprintRange range;
                double score = 0.0;
            };
            std::vector<LowCand> lowPool;
            for (const auto& el : pool) {
                const auto& sf = el.c->sourceFeatures;
                if (!sf.hasDetailedFeatures) continue;
                const double c40 = curLow.valid40to90 ? static_cast<double>(sf.low40to90) : 0.0;
                const double c90 = static_cast<double>(sf.low90to180);
                if (c40 + c90 < 0.08) continue;
                const double matchScore = w40 * c40 + w90 * c90;
                const double stabScore = sf.lowStabilityValid ? static_cast<double>(sf.lowStability) : 0.35;
                const double atkPen = (el.c->attack && sf.earlyRatio > 0.70f) ? 0.15 : 0.0;
                const double sc = 0.60 * matchScore + 0.40 * stabScore - atkPen;
                lowPool.push_back({el.c, el.range, sc});
            }
            std::sort(lowPool.begin(), lowPool.end(), [](const LowCand& a, const LowCand& b) {
                const auto qa = static_cast<std::int64_t>(std::llround(a.score * 1e6));
                const auto qb = static_cast<std::int64_t>(std::llround(b.score * 1e6));
                if (qa != qb) return qa > qb;
                return a.c->id < b.c->id;
            });

            // Detailed evaluation on top 2 low candidates only!
            const std::size_t lowChecks = std::min<std::size_t>(2, lowPool.size());
            double bestLowDetail = 0.0;
            std::optional<ImprintRange> bestLowRange;
            for (std::size_t k = 0; k < lowChecks; ++k) {
                if (cancel) cancel->throwIfCancelled();
                const auto pcmL = readCleanRangePcm(reader, lowPool[k].range);
                if (pcmL.empty()) continue;
                const auto ml = measureLowBands(pcmL, fs, 0);
                if (!ml.valid || ml.combinedShare() < 0.10) continue;
                const double detailMatch = w40 * ml.share40to90 + w90 * ml.share90to180;
                if (detailMatch > bestLowDetail) {
                    bestLowDetail = detailMatch;
                    bestLowRange = lowPool[k].range;
                }
            }
            if (bestLowRange.has_value()) {
                plan.lowDonor = bestLowRange;
            } else {
                plan.lowOmittedReason = "no_eligible_low_donor";
            }
        } else {
            plan.lowOmittedReason = "low_sufficient";
        }
    } else if (roleIndex == 0 && shotPlan.bodyLocked) {
        plan.lowOmittedReason = "body_locked";
    }

    if (!plan.envelopeDonor.has_value() && !plan.fillDonor.has_value() &&
        !plan.lowDonor.has_value() && plan.commonCandidateIds.empty()) {
        plan.omittedReason = "no_eligible_donor";
    }
    plan.imprintFingerprint = computeImprintFingerprint(
        idx.contentFingerprint, idx.firstSourceFrame, idx.endSourceFrame, idx.engineHz, plan,
        commonEnv, shotPlan.bodyLocked);
    return plan;
}

PreparedShot applyShotImprint(const io::SourceReader& reader, const PreparedShot& inputShot,
                              const ShotPlan& shotPlan, const ImprintPlan& imprintPlan,
                              const ImprintSettings& settings,
                              const CommonKitEnvelope* commonEnv,
                              const RoleGapGoal* roleGoal, bool useCommonTerm,
                              core::CancelToken* cancel,
                              std::atomic<size_t>* measurementCalls) {
    PreparedShot out = inputShot;
    out.imprintReport = ImprintReport{};
    out.imprintReport.imprintVersion = std::string(imprintVersionString(settings.version));
    out.imprintReport.amount = (settings.version != ImprintVersion::OffV0)
                                   ? validateImprint(settings.amount)
                                   : 0.0;
    out.imprintReport.imprintFingerprint = imprintPlan.imprintFingerprint;
    out.imprintReport.envelopeDonor = imprintPlan.envelopeDonor;
    out.imprintReport.fillDonor = imprintPlan.fillDonor;
    out.imprintReport.lowDonor = imprintPlan.lowDonor;
    out.imprintReport.commonCandidateIds = imprintPlan.commonCandidateIds;
    out.imprintReport.lowOmittedReason = imprintPlan.lowOmittedReason;

    // Exact bypass at m == 0 or off-v0: zero reads, zero STFT, zero re-measurement!
    if (!settings.active()) {
        out.imprintReport.omittedReason = "imprint_zero_or_off";
        return out;
    }
    if (inputShot.pcm.empty() || inputShot.pcm[0].empty() || inputShot.peak <= 1e-9 ||
        inputShot.activeRms <= 1e-9 || inputShot.sampleRate <= 0) {
        out.imprintReport.omittedReason = "silent_or_invalid_shot";
        return out;
    }

    if (cancel) cancel->throwIfCancelled();

    const int fs = inputShot.sampleRate;
    const int chs = static_cast<int>(inputShot.pcm.size());
    const int outLen = static_cast<int>(inputShot.pcm[0].size());
    const int lead = std::clamp(inputShot.leadFrames, 0, outLen);
    const int roleIndex = shotPlan.roleIndex;
    const double m = out.imprintReport.amount;

    // 1. P5.2: Attack-preserving time-varying ERB envelope transfer
    drum::Channels envDonorPcm;
    if (imprintPlan.envelopeDonor.has_value()) {
        envDonorPcm = readCleanRangePcm(reader, *imprintPlan.envelopeDonor);
    }
    const auto envRes = runEnvelopeTransfer(
        inputShot.pcm, fs, lead, roleIndex, envDonorPcm.empty() ? nullptr : &envDonorPcm,
        commonEnv, m, useCommonTerm, cancel, settings.version);
    drum::Channels working = envRes.pcm;
    out.imprintReport.envelopeApplied = envRes.applied;

    // 2. P5.3: Selective time-frequency gap filling from SOURCE donor
    if (roleGoal && roleGoal->valid && imprintPlan.fillDonor.has_value()) {
        const auto& erbMap = detail::cachedErbMap(fs);
        const auto defMap = computeDeficitMap(envRes.postSmoothEnergy, fs, lead, outLen, roleIndex, *roleGoal);
        out.imprintReport.deficitBefore = defMap.totalDeficit;
        out.imprintReport.deficitAfter = defMap.totalDeficit;

        if (defMap.totalDeficit > kFloorPower) {
            const drum::Channels donorRaw =
                (imprintPlan.envelopeDonor.has_value() && *imprintPlan.fillDonor == *imprintPlan.envelopeDonor &&
                 !envDonorPcm.empty())
                    ? envDonorPcm
                    : readCleanRangePcm(reader, *imprintPlan.fillDonor);

            if (!donorRaw.empty() && !donorRaw[0].empty()) {
                // Align donor into shot's post-5ms active window (strictly within donor valid range, 5ms fades!)
                const int protectFrames = static_cast<int>(std::llround(kProtectMs * fs / 1000.0));
                const int alignStart = std::min(outLen, lead + protectFrames);
                const int donorLen = static_cast<int>(donorRaw[0].size());
                const int copyLen = std::min(donorLen, std::max(0, outLen - alignStart));

                if (copyLen > 16) {
                    drum::Channels alignedDonor(static_cast<std::size_t>(chs),
                                                drum::Signal(static_cast<std::size_t>(outLen), 0.0));
                    const int fadeFrames = std::min(copyLen / 3, std::max(8, fs * 5 / 1000));
                    for (int i = 0; i < copyLen; ++i) {
                        double env = 1.0;
                        if (i < fadeFrames) {
                            env *= 0.5 - 0.5 * std::cos(pi * static_cast<double>(i) / static_cast<double>(fadeFrames));
                        }
                        if (copyLen - 1 - i < fadeFrames) {
                            env *= 0.5 - 0.5 * std::cos(pi * static_cast<double>(copyLen - 1 - i) /
                                                        static_cast<double>(fadeFrames));
                        }
                        for (int c = 0; c < chs; ++c) {
                            const std::size_t sc =
                                std::min<std::size_t>(static_cast<std::size_t>(c), donorRaw.size() - 1);
                            alignedDonor[static_cast<std::size_t>(c)][static_cast<std::size_t>(alignStart + i)] =
                                donorRaw[sc][static_cast<std::size_t>(i)] * env;
                        }
                    }

                    auto stftD = detail::forwardStft(alignedDonor, kStftSize, cancel);
                    const auto smoothD = smoothErbMap(detail::computeErbEnergyMap(stftD, erbMap));
                    const int numFrames = stftD.numFrames;

                    // Compute fillGain mask per (f, b), then smooth across time & frequency!
                    std::vector<std::array<double, kErbBands>> rawMask(static_cast<std::size_t>(numFrames));
                    std::array<bool, kErbBands> bandUsed{};
                    bool anyMask = false;
                    for (int f = 0; f < numFrames; ++f) {
                        rawMask[static_cast<std::size_t>(f)].fill(0.0);
                        for (int b = 0; b < kErbBands; ++b) {
                            const double gVal = defMap.goal[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)];
                            const double cVal = envRes.postSmoothEnergy[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)];
                            const double dVal = smoothD[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)];
                            const double hz = erbMap.bandCenterHz[static_cast<std::size_t>(b)];
                            const double conf = roleEnvelopeWeight(roleIndex, hz);
                            const double fg = fillGain(gVal, cVal, dVal, defMap.bandFloor, m, conf);
                            if (fg > 1e-4) {
                                rawMask[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)] = fg;
                                bandUsed[static_cast<std::size_t>(b)] = true;
                                anyMask = true;
                            }
                        }
                    }

                    if (anyMask) {
                        const auto smMask = smoothErbMap(rawMask);
                        for (int f = 0; f < numFrames; ++f) {
                            for (int k = 0; k < kStftBins; ++k) {
                                const auto& bw = erbMap.bins[static_cast<std::size_t>(k)];
                                double g = 0.0;
                                if (bw.active) {
                                    g = bw.w0 * smMask[static_cast<std::size_t>(f)][static_cast<std::size_t>(bw.b0)] +
                                        bw.w1 * smMask[static_cast<std::size_t>(f)][static_cast<std::size_t>(bw.b1)];
                                }
                                stftD.specL[static_cast<std::size_t>(f)][static_cast<std::size_t>(k)] *= g;
                                if (chs == 2) stftD.specR[static_cast<std::size_t>(f)][static_cast<std::size_t>(k)] *= g;
                            }
                        }
                        auto fillPcm = detail::inverseStftOverlapAdd(stftD, cancel);

                        // Apply 5ms attack protection + 10ms ramp + 5ms tail close to fillPcm!
                        const int tailClose = std::max(8, fs * 5 / 1000);
                        for (int i = 0; i < outLen; ++i) {
                            const double ms = 1000.0 * static_cast<double>(i - lead) / static_cast<double>(fs);
                            double w = 0.0;
                            if (ms > kProtectMs) {
                                const double u = std::clamp((ms - kProtectMs) / kRampMs, 0.0, 1.0);
                                w = 0.5 - 0.5 * std::cos(pi * u);
                                const int rem = outLen - 1 - i;
                                if (rem < tailClose) {
                                    w *= 0.5 - 0.5 * std::cos(pi * static_cast<double>(rem) /
                                                              static_cast<double>(tailClose));
                                }
                            }
                            for (int c = 0; c < chs; ++c) {
                                fillPcm[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] *= w;
                            }
                        }

                        // Post-combine verification (SOUND-P5 §4.4): verify deficit actually dropped without
                        // over-pushing already-strong bands; halve once on failure, else cancel fill!
                        auto evaluateCombined = [&](double scale, drum::Channels& candOut,
                                                    double& outDeficit, double& outStrongExcess) {
                            candOut = working;
                            for (int c = 0; c < chs; ++c) {
                                for (int i = 0; i < outLen; ++i) {
                                    candOut[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] +=
                                        scale * fillPcm[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)];
                                }
                            }
                            const auto cStft = detail::forwardStft(candOut, kStftSize, cancel);
                            const auto cSmooth = smoothErbMap(detail::computeErbEnergyMap(cStft, erbMap));
                            outDeficit = 0.0;
                            outStrongExcess = 0.0;
                            double strongBase = 0.0;
                            for (int f = 0; f < numFrames; ++f) {
                                for (int b = 0; b < kErbBands; ++b) {
                                    const double gVal = defMap.goal[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)];
                                    const double prevVal = envRes.postSmoothEnergy[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)];
                                    const double newVal = cSmooth[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)];
                                    if (defMap.deficit[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)] > 0.0) {
                                        outDeficit += std::max(0.0, gVal - newVal);
                                    } else if (gVal > defMap.bandFloor && prevVal >= gVal) {
                                        strongBase += prevVal;
                                        outStrongExcess += std::max(0.0, newVal - prevVal);
                                    }
                                }
                            }
                            outStrongExcess = (strongBase > kFloorPower) ? (outStrongExcess / strongBase) : 0.0;
                        };

                        drum::Channels candFull;
                        double defFull = defMap.totalDeficit, excessFull = 0.0;
                        evaluateCombined(1.0, candFull, defFull, excessFull);
                        if (defFull < defMap.totalDeficit * 0.985 && excessFull < 0.35) {
                            working = std::move(candFull);
                            out.imprintReport.deficitAfter = defFull;
                            out.imprintReport.fillApplied = true;
                        } else {
                            drum::Channels candHalf;
                            double defHalf = defMap.totalDeficit, excessHalf = 0.0;
                            evaluateCombined(0.5, candHalf, defHalf, excessHalf);
                            if (defHalf < defMap.totalDeficit * 0.99 && excessHalf < 0.25) {
                                working = std::move(candHalf);
                                out.imprintReport.deficitAfter = defHalf;
                                out.imprintReport.fillApplied = true;
                            } else {
                                out.imprintReport.omittedReason = "fill_cancelled_phase_or_excess";
                            }
                        }

                        if (out.imprintReport.fillApplied) {
                            for (int b = 0; b < kErbBands; ++b) {
                                if (bandUsed[static_cast<std::size_t>(b)]) {
                                    out.imprintReport.filledErbBands.push_back(b);
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // 2b. SOUND-P5.5 A2: Independent Kick-only <180 Hz low-end fill (runs regardless of mid/high fillDonor!).
    if (roleIndex == 0 && !shotPlan.bodyLocked && roleGoal && roleGoal->lowValid &&
        imprintPlan.lowDonor.has_value()) {
        const auto lowBeforeMeas = measureLowBands(working, fs, lead);
        out.imprintReport.lowBefore = lowBeforeMeas.combinedShare();
        out.imprintReport.lowAfter = out.imprintReport.lowBefore;
        const double goalLowShare =
            (lowBeforeMeas.valid40to90 ? roleGoal->lowShareMedian[0] : 0.0) + roleGoal->lowShareMedian[1];
        if (lowBeforeMeas.valid && goalLowShare > 0.12 &&
            lowBeforeMeas.combinedShare() < goalLowShare * 0.45) {
            const auto lowRaw = readCleanRangePcm(reader, *imprintPlan.lowDonor);
            const int protectFrames = static_cast<int>(std::llround(kProtectMs * fs / 1000.0));
            const int alignStart = std::min(outLen, lead + protectFrames);
            const int donorLen = lowRaw.empty() ? 0 : static_cast<int>(lowRaw[0].size());
            const int copyLen = std::min(donorLen, std::max(0, outLen - alignStart));
            if (copyLen > fs * 30 / 1000) {
                drum::Channels alignedLow(static_cast<std::size_t>(chs),
                                          drum::Signal(static_cast<std::size_t>(outLen), 0.0));
                const int fadeFrames = std::min(copyLen / 3, std::max(8, fs * 6 / 1000));
                for (int i = 0; i < copyLen; ++i) {
                    double env = 1.0;
                    if (i < fadeFrames) {
                        env *= 0.5 - 0.5 * std::cos(pi * static_cast<double>(i) / static_cast<double>(fadeFrames));
                    }
                    if (copyLen - 1 - i < fadeFrames) {
                        env *= 0.5 - 0.5 * std::cos(pi * static_cast<double>(copyLen - 1 - i) /
                                                    static_cast<double>(fadeFrames));
                    }
                    for (int c = 0; c < chs; ++c) {
                        const std::size_t sc =
                            std::min<std::size_t>(static_cast<std::size_t>(c), lowRaw.size() - 1);
                        alignedLow[static_cast<std::size_t>(c)][static_cast<std::size_t>(alignStart + i)] =
                            lowRaw[sc][static_cast<std::size_t>(i)] * env;
                    }
                }
                const auto loDonor = lowPass180(alignedLow, fs);
                const double totalRms = activeRms100ms(working, fs, lead);
                const double dLoRms = activeRms100ms(loDonor, fs, lead);
                if (dLoRms > 1e-5 && totalRms > 1e-6) {
                    const double baseLowGain =
                        std::clamp(0.30 * m * (totalRms * std::sqrt(goalLowShare) / dLoRms), 0.0, 0.35);
                    auto tryLowGain = [&](double g, drum::Channels& candOut, LowBandMeasure& measOut) -> bool {
                        candOut = working;
                        for (int i = alignStart; i < outLen; ++i) {
                            const double u = std::clamp(
                                (1000.0 * static_cast<double>(i - lead) / static_cast<double>(fs) - kProtectMs) /
                                    kRampMs,
                                0.0, 1.0);
                            const double w = 0.5 - 0.5 * std::cos(pi * u);
                            for (int c = 0; c < chs; ++c) {
                                candOut[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] +=
                                    g * w * loDonor[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)];
                            }
                        }
                        measOut = measureLowBands(candOut, fs, lead);
                        const bool stereoImproved = measOut.stereoLowPower > lowBeforeMeas.stereoLowPower * 1.04;
                        const bool monoImproved = measOut.monoLowPower > lowBeforeMeas.monoLowPower * 1.03;
                        const bool notExcessive = measOut.combinedShare() <= std::min(0.85, goalLowShare * 2.2);
                        return stereoImproved && monoImproved && notExcessive;
                    };

                    drum::Channels candLow;
                    LowBandMeasure measLow;
                    if (tryLowGain(baseLowGain, candLow, measLow)) {
                        working = std::move(candLow);
                        out.imprintReport.lowFillApplied = true;
                        out.imprintReport.lowAfter = measLow.combinedShare();
                        out.imprintReport.lowOmittedReason.clear();
                    } else if (tryLowGain(0.5 * baseLowGain, candLow, measLow)) {
                        working = std::move(candLow);
                        out.imprintReport.lowFillApplied = true;
                        out.imprintReport.lowAfter = measLow.combinedShare();
                        out.imprintReport.lowOmittedReason.clear();
                    } else {
                        out.imprintReport.lowOmittedReason = "low_fill_no_improvement";
                    }
                }
            }
        }
    } else if (roleIndex == 0 && shotPlan.bodyLocked) {
        out.imprintReport.lowOmittedReason = "body_locked";
    }

    // 3. Safety limits: preserve attack peak, bound broadband RMS shift (+-3 dB), common 0.95 peak cap!
    const int atkEnd = std::min(outLen, lead + static_cast<int>(std::llround(fs * 0.012)));
    const double atkBefore = windowPeak(inputShot.pcm, lead, atkEnd);
    const double atkAfter = windowPeak(working, lead, atkEnd);
    if (atkBefore > 1e-6 && atkAfter < atkBefore * 0.84) {
        // Halve net delta once if attack softened noticeably
        for (int c = 0; c < chs; ++c) {
            for (int i = 0; i < outLen; ++i) {
                const double orig = inputShot.pcm[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)];
                working[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] =
                    orig + 0.5 * (working[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] - orig);
            }
        }
    }

    const double rmsBefore = inputShot.activeRms;
    const double rmsAfter = activeRms100ms(working, fs, lead);
    if (rmsBefore > 1e-6 && rmsAfter > 1e-6) {
        const double ratio = rmsAfter / rmsBefore;
        // Clamp broadband RMS shift to [-3 dB, +3 dB] on the post-5ms delta!
        if (ratio > 1.4125 || ratio < 0.7079) {
            const double targetRms = std::clamp(rmsAfter, rmsBefore * 0.7079, rmsBefore * 1.4125);
            const double sc = targetRms / rmsAfter;
            for (int i = 0; i < outLen; ++i) {
                const double ms = 1000.0 * static_cast<double>(i - lead) / static_cast<double>(fs);
                if (ms <= kProtectMs) continue;
                const double u = std::clamp((ms - kProtectMs) / kRampMs, 0.0, 1.0);
                const double w = 0.5 - 0.5 * std::cos(pi * u);
                const double g = 1.0 + w * (sc - 1.0);
                for (int c = 0; c < chs; ++c) {
                    working[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] *= g;
                }
            }
        }
    }

    // Verify finite & apply common L/R 0.95 peak cap
    double pk = 0.0;
    for (const auto& ch : working) {
        for (double v : ch) {
            if (!std::isfinite(v)) {
                throw core::EngineError(core::ErrorCode::InvalidPcm, "Non-finite sample in P5 imprint");
            }
            pk = std::max(pk, std::abs(v));
        }
    }
    if (pk > 0.95) {
        const double sc = 0.95 / pk;
        for (auto& ch : working) for (double& v : ch) v *= sc;
        pk = 0.95;
    }

    out.pcm = std::move(working);
    out.lengthFrames = outLen;
    out.leadFrames = lead;
    out.peak = pk;
    out.activeRms = activeRms100ms(out.pcm, fs, lead);
    if (out.imprintReport.lowFillApplied) {
        out.imprintReport.lowAfter = measureLowBands(out.pcm, fs, lead).combinedShare();
    }
    if (measurementCalls) ++(*measurementCalls);
    out.renderedFeatures = analysis::measureEvent(out.pcm, fs, lead, std::max(1, outLen - lead));
    return out;
}

} // namespace d2::rendering
