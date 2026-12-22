#include "analysis.hpp"
#include "sha256.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <limits>
#include <numbers>
#include <numeric>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace d2::analysis {
namespace {

using Clock = std::chrono::steady_clock;
using C = std::complex<double>;
constexpr double pi = std::numbers::pi;

void fftRadix2(std::vector<C>& a) {
    const int n = static_cast<int>(a.size());
    for (int i = 1, j = 0; i < n; ++i) {
        int bit = n >> 1;
        while (j & bit) {
            j ^= bit;
            bit >>= 1;
        }
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (int width = 2; width <= n; width *= 2) {
        const C step = std::polar(1.0, -2.0 * pi / static_cast<double>(width));
        for (int k = 0; k < n; k += width) {
            C w = 1.0;
            for (int i = k; i < k + width / 2; ++i) {
                const C x = a[i];
                const C y = w * a[i + width / 2];
                a[i] = x + y;
                a[i + width / 2] = x - y;
                w *= step;
            }
        }
    }
}

int bandIndexForHz(double hz) noexcept {
    if (hz < 180.0) return 0; // sub / low
    if (hz < 800.0) return 1; // low-mid
    if (hz < 3500.0) return 2; // high-mid
    return 3; // high
}

double elapsedMs(Clock::time_point a, Clock::time_point b) noexcept {
    return std::chrono::duration<double, std::milli>(b - a).count();
}

// Fraction of FFT bin [binLo, binHi] overlapping [rangeLo, rangeHi].
double overlapFraction(double binLo, double binHi, double rangeLo, double rangeHi) noexcept {
    const double lo = std::max(binLo, rangeLo);
    const double hi = std::min(binHi, rangeHi);
    const double w = binHi - binLo;
    return (hi > lo && w > 0.0) ? (hi - lo) / w : 0.0;
}

// Streaming 6-band causal 1-pole LPF difference bank (SOUND-P1 §3.2).
// Cutoffs: 180, 500, 1500, 3500, 8000 Hz. Block-size invariant!
class StreamingBandTracker {
public:
    StreamingBandTracker(int fs, int channels)
        : fs_(fs), channels_(std::clamp(channels, 1, 2)), binLen_(std::max(1, fs / 100)) {
        static constexpr std::array<double, 5> kCutoffs{180.0, 500.0, 1500.0, 3500.0, 8000.0};
        for (std::size_t k = 0; k < 5; ++k) {
            alpha_[k] = 1.0 - std::exp(-2.0 * pi * kCutoffs[k] / static_cast<double>(fs_));
        }
        reset();
    }

    void reset() {
        for (auto& ch : lp_) ch.fill(0.0);
        acc_.fill(0.0);
        inBin_ = 0;
    }

    void push(drum::View left, drum::View right, std::vector<CoarseBin>& out) {
        const std::size_t n = left.size();
        const bool stereo = (channels_ == 2 && right.size() == n);
        for (std::size_t i = 0; i < n; ++i) {
            processChannel(0, left[i]);
            if (stereo) processChannel(1, right[i]);
            ++inBin_;
            if (inBin_ >= binLen_) {
                emitBin(out);
            }
        }
    }

    void finish(std::vector<CoarseBin>& out) {
        if (inBin_ > 0) {
            emitBin(out);
        }
    }

private:
    void processChannel(int c, double x) noexcept {
        auto& st = lp_[static_cast<std::size_t>(c)];
        for (int k = 0; k < 5; ++k) {
            st[static_cast<std::size_t>(k)] += alpha_[static_cast<std::size_t>(k)] *
                                               (x - st[static_cast<std::size_t>(k)]);
        }
        const double b0 = st[0];
        const double b1 = st[1] - st[0];
        const double b2 = st[2] - st[1];
        const double b3 = st[3] - st[2];
        const double b4 = st[4] - st[3];
        const double b5 = x - st[4];
        // Per-channel squared sum accumulated BEFORE combining channels (anti-phase safe!).
        acc_[0] += b0 * b0;
        acc_[1] += b1 * b1;
        acc_[2] += b2 * b2;
        acc_[3] += b3 * b3;
        acc_[4] += b4 * b4;
        acc_[5] += b5 * b5;
    }

    void emitBin(std::vector<CoarseBin>& out) {
        CoarseBin cb;
        const double denom = static_cast<double>(std::max(1, inBin_) * channels_);
        double total = 0.0;
        for (std::size_t b = 0; b < 6; ++b) {
            const double p = acc_[b] / denom;
            cb.bandEnergy[b] = static_cast<float>(p);
            total += p;
        }
        cb.totalBandPower = static_cast<float>(total);
        out.push_back(cb);
        acc_.fill(0.0);
        inBin_ = 0;
    }

    int fs_;
    int channels_;
    int binLen_;
    std::array<double, 5> alpha_{};
    std::array<std::array<double, 5>, 2> lp_{};
    std::array<double, 6> acc_{};
    int inBin_ = 0;
};

struct CoarseCand {
    int binIndex = 0;
    int region = 0;
    bool attack = false;
    bool isProtected = false;
    bool isQuietPath = false;
    std::string protectedId;
    std::uint8_t evidenceMask = 0;
    std::array<float, 5> evidence{}; // 0:attack, 1:sustain, 2:friction, 3:tail, 4:transition
    double quality = 0.0;
    double utility = 0.0;
    int primaryPath = 0;
};

double coarseDistance(const BaseSourceScan& base, const CoarseCand& a, const CoarseCand& b) noexcept {
    const auto& ba = base.coarse[static_cast<std::size_t>(a.binIndex)];
    const auto& bb = base.coarse[static_cast<std::size_t>(b.binIndex)];
    double bandL1 = 0.0;
    for (std::size_t k = 0; k < 6; ++k) {
        bandL1 += std::abs(static_cast<double>(ba.bandShare[k]) - static_cast<double>(bb.bandShare[k]));
    }
    const double bandDist = std::clamp(0.5 * bandL1, 0.0, 1.0);
    const double brightDist = std::abs(static_cast<double>(ba.brightRatio) - static_cast<double>(bb.brightRatio));
    double evDiff = 0.0;
    for (std::size_t k = 0; k < 5; ++k) {
        evDiff += std::abs(static_cast<double>(a.evidence[k]) - static_cast<double>(b.evidence[k]));
    }
    evDiff /= 5.0;
    const double crestA = std::clamp(base.probes[static_cast<std::size_t>(a.binIndex)].crest / 10.0, 0.0, 1.0);
    const double crestB = std::clamp(base.probes[static_cast<std::size_t>(b.binIndex)].crest / 10.0, 0.0, 1.0);
    const double crestDist = std::abs(crestA - crestB);
    return std::clamp(0.50 * bandDist + 0.20 * brightDist + 0.15 * evDiff + 0.15 * crestDist, 0.0, 1.0);
}

// Compute normalized FFT power spectrum for a real Hann window of length winLen zero-padded to fftSize.
// Returns bin powers [0..fftSize/2] normalized by (winSqSum * channels) with DC=0.
std::vector<double> computeWindowPowerSpectrum(const drum::Channels& pcm, int startIdx, int winLen,
                                               int validLimit, int fftSize) {
    const int bins = fftSize / 2 + 1;
    std::vector<double> power(static_cast<std::size_t>(bins), 0.0);
    if (pcm.empty() || winLen <= 0 || fftSize < winLen) return power;

    std::vector<double> hann(static_cast<std::size_t>(winLen), 0.0);
    double winSqSum = 0.0;
    for (int i = 0; i < winLen; ++i) {
        const double w = (winLen > 1) ? (0.5 - 0.5 * std::cos(2.0 * pi * i / static_cast<double>(winLen))) : 1.0;
        hann[static_cast<std::size_t>(i)] = w;
        winSqSum += w * w;
    }
    if (winSqSum <= 1e-18) return power;

    const int pcmLen = static_cast<int>(pcm[0].size());
    const int limit = std::min(pcmLen, validLimit);
    std::vector<C> buf(static_cast<std::size_t>(fftSize));
    const double norm = 1.0 / (winSqSum * static_cast<double>(fftSize) * static_cast<double>(pcm.size()));

    for (std::size_t c = 0; c < pcm.size(); ++c) {
        std::fill(buf.begin(), buf.end(), C{0.0, 0.0});
        for (int i = 0; i < winLen; ++i) {
            const int idx = startIdx + i;
            if (idx >= 0 && idx < limit) {
                buf[static_cast<std::size_t>(i)] = pcm[c][static_cast<std::size_t>(idx)] * hann[static_cast<std::size_t>(i)];
            }
        }
        fftRadix2(buf);
        // Exclude DC (k=0) and sum channel powers without downmixing (anti-phase safe).
        for (int k = 1; k < bins; ++k) {
            power[static_cast<std::size_t>(k)] += std::norm(buf[static_cast<std::size_t>(k)]) * norm;
        }
    }
    return power;
}

// Legacy P0 candidate selection preserved verbatim for SP1-01 / legacy-v0 session restore.
std::vector<CandidateEntry> selectCandidatesLegacy(const io::SourceReader& reader,
                                                   std::span<const drum::Probe> probes,
                                                   const IndexOptions& opts) {
    const auto& inf = reader.info();
    const int regions = std::clamp(opts.regions, 1, 64);
    const double sens = std::clamp(opts.sensitivity, 0.0, 100.0);

    std::vector<drum::Candidate> raw;
    if (std::abs(sens - 50.0) < 1e-6) {
        raw = core::ref::shortlist(probes, regions);
    } else {
        const double riseMin = std::clamp(0.18 + (50.0 - sens) * 0.0024, 0.05, 0.40);
        const double floorScale = std::clamp(0.01 * std::pow(10.0, (50.0 - sens) / 100.0), 0.001, 0.1);
        const int count = static_cast<int>(probes.size());
        if (count > 0) {
            auto available = [&](int i) {
                for (const auto& p : raw) {
                    if (std::abs(p.start - probes[static_cast<std::size_t>(i)].start) < 5 * probes[0].bin) {
                        return false;
                    }
                }
                return true;
            };
            for (int r = 0; r < regions; ++r) {
                const int start = r * count / regions;
                const int end = (r + 1) * count / regions;
                double floor = 1e-5;
                for (int i = start; i < end; ++i) {
                    floor = std::max(floor, probes[static_cast<std::size_t>(i)].rms * floorScale);
                }
                for (bool attack : {true, false}) {
                    int best = -1;
                    double score = -1.0;
                    for (int i = start; i < end; ++i) {
                        const auto& b = probes[static_cast<std::size_t>(i)];
                        if (b.rms < floor || !available(i)) continue;
                        const double rise = b.novelty / b.rms;
                        if (attack && (rise < riseMin || (i == 0 && b.crest < 2.0))) continue;
                        if (!attack && (rise > 0.15 || i + 1 == count ||
                                        probes[static_cast<std::size_t>(i + 1)].rms < b.rms * 0.55)) {
                            continue;
                        }
                        const double s =
                            attack ? rise * (1.0 + std::min(10.0, b.crest) * 0.1)
                                   : b.rms / (1.0 + std::abs(b.rms - probes[static_cast<std::size_t>(i + 1)].rms) / b.rms);
                        if (s > score) {
                            best = i;
                            score = s;
                        }
                    }
                    if (best >= 0) raw.push_back({probes[static_cast<std::size_t>(best)].start, attack, score});
                }
            }
        }
    }

    double globalMaxRms = 0.0;
    for (const auto& p : probes) globalMaxRms = std::max(globalMaxRms, p.rms);
    const double globalFloor = std::max(1e-5, globalMaxRms * 0.01);

    const int binLen = inf.engineHz / 100;
    std::vector<CandidateEntry> entries;
    entries.reserve(raw.size());
    for (const auto& cand : raw) {
        const int binIdx = cand.start / binLen;
        if (binIdx < 0 || binIdx >= static_cast<int>(probes.size())) continue;
        const auto& probe = probes[static_cast<std::size_t>(binIdx)];
        if (probe.rms < globalFloor) continue;
        auto win = gatherWindow(reader, probe, cand.attack);

        CandidateEntry e;
        e.id = makeCandidateId(inf.contentFingerprint, inf.firstSourceFrame, inf.endSourceFrame,
                               cand.start, cand.attack);
        e.attack = cand.attack;
        e.binIndex = binIdx;
        e.binStartFrame = cand.start;
        e.impactFrame = win.base + win.hit;
        e.sourceFrame = inf.decodedOrigin + inf.firstSourceFrame +
                        core::mapSourceToInternalFrame(e.impactFrame, 0, inf.engineHz, inf.sourceHz);
        e.score = cand.score;
        e.selectionUtility = cand.score;
        e.timbre = computeTimbreFeatures(win.pcm, inf.engineHz, win.hit, inf.engineHz / 10);
        entries.push_back(std::move(e));
    }
    return entries;
}

// Compute role affinities per SOUND-P1 §5.1.
void computeRoleAffinities(SourceFeatures& sf) noexcept {
    // Band groupings from 6-band share (<180, 180-500, 500-1500, 1500-3500, 3500-8000, >=8000)
    const double low = static_cast<double>(sf.bandShare[0]);
    const double mid = static_cast<double>(sf.bandShare[1]) +
                       static_cast<double>(sf.bandShare[2]) +
                       static_cast<double>(sf.bandShare[3]);
    const double high = static_cast<double>(sf.bandShare[4]) +
                        static_cast<double>(sf.bandShare[5]);

    const double atk = std::clamp(static_cast<double>(sf.evidence[0]), 0.0, 1.0);
    const double sus = std::clamp(static_cast<double>(sf.evidence[1]), 0.0, 1.0);
    const double fric = std::clamp(static_cast<double>(sf.evidence[2]), 0.0, 1.0);
    const double tail = std::clamp(static_cast<double>(sf.evidence[3]), 0.0, 1.0);
    const double trans = std::clamp(static_cast<double>(sf.evidence[4]), 0.0, 1.0);

    auto shortnessForBand = [&](int b) -> std::pair<double, bool> {
        // Unmeasured decay must NOT be treated as short! (SOUND-P1 §5.1)
        if (!sf.decayValid[static_cast<std::size_t>(b)] || !sf.decayMeasured[static_cast<std::size_t>(b)]) {
            return {0.0, false};
        }
        const double t20 = static_cast<double>(sf.decayMs[static_cast<std::size_t>(b)]);
        return {1.0 - std::clamp((t20 - 20.0) / 180.0, 0.0, 1.0), true};
    };

    // Kick: 0.40 low + 0.25 attack + 0.20 lowStability + 0.15 earlyRatio
    {
        double num = 0.40 * low + 0.25 * atk + 0.15 * static_cast<double>(sf.earlyRatio);
        double den = 0.80;
        if (sf.lowStabilityValid) {
            num += 0.20 * static_cast<double>(sf.lowStability);
            den += 0.20;
        }
        // Gate by primary low presence so bright clicks with no low energy don't inflate Kick!
        const double raw = (den > 0.0) ? (num / den) : 0.0;
        const double lowGate = std::clamp(low / 0.18, 0.15, 1.0);
        sf.affinity[0] = static_cast<float>(std::clamp(raw * lowGate, 0.0, 1.0));
    }

    // Snare: 0.30 mid + 0.30 attack + 0.25 friction + 0.15 shortness (mid band 1 or 2)
    {
        double num = 0.30 * mid + 0.30 * atk + 0.25 * fric;
        double den = 0.85;
        auto [sh1, ok1] = shortnessForBand(1);
        auto [sh2, ok2] = shortnessForBand(2);
        if (ok1 || ok2) {
            const double sh = (ok1 && ok2) ? 0.5 * (sh1 + sh2) : (ok1 ? sh1 : sh2);
            num += 0.15 * sh;
            den += 0.15;
        }
        const double raw = (den > 0.0) ? (num / den) : 0.0;
        const double midGate = std::clamp((mid + 0.35 * fric) / 0.25, 0.20, 1.0);
        sf.affinity[1] = static_cast<float>(std::clamp(raw * midGate, 0.0, 1.0));
    }

    // Hat: 0.35 high + 0.30 friction + 0.20 shortness (band 3) + 0.15 flatness
    {
        double num = 0.35 * high + 0.30 * fric + 0.15 * static_cast<double>(sf.flatness);
        double den = 0.80;
        auto [sh3, ok3] = shortnessForBand(3);
        if (ok3) {
            num += 0.20 * sh3;
            den += 0.20;
        }
        const double raw = (den > 0.0) ? (num / den) : 0.0;
        const double hiGate = std::clamp((high + 0.30 * fric) / 0.22, 0.15, 1.0);
        sf.affinity[2] = static_cast<float>(std::clamp(raw * hiGate, 0.0, 1.0));
    }

    // Texture: 0.30 transition + 0.25 tail + 0.25 sustain + 0.20 friction
    {
        const double raw = 0.30 * trans + 0.25 * tail + 0.25 * sus + 0.20 * fric;
        sf.affinity[3] = static_cast<float>(std::clamp(raw, 0.0, 1.0));
    }
}

} // namespace

std::string makeCandidateId(const std::string& fingerprint, core::Frame firstSourceFrame,
                            core::Frame endSourceFrame, core::Frame binStartFrame, bool attack,
                            std::string_view analysisVersion) {
    std::ostringstream key;
    key << fingerprint << "|" << firstSourceFrame << ":" << endSourceFrame << "|" << binStartFrame
        << "|" << (attack ? "atk" : "sus") << "|" << analysisVersion;
    return (attack ? "atk-" : "sus-") + core::Sha256::hashString(key.str()).substr(0, 12);
}

std::string makeResidualCandidateId(const std::string& parentCandidateId, core::Frame firstFrame,
                                    core::Frame endFrame, std::string_view processingVersion) {
    std::ostringstream key;
    key << parentCandidateId << "|" << firstFrame << ":" << endFrame << "|residual|"
        << processingVersion;
    return "res-" + core::Sha256::hashString(key.str()).substr(0, 12);
}

void finalizeSourceFeatures(SourceFeatures& sf, const std::array<float, 5>& coarseEvidence,
                            std::uint8_t evidenceMask) noexcept {
    sf.evidence = coarseEvidence;
    sf.evidenceMask = evidenceMask;
    sf.nearestId.clear();
    sf.nearestDistance = -1.0f;
    sf.nearDuplicate = false;

    const double hiShare = static_cast<double>(sf.bandShare[3]) +
                           static_cast<double>(sf.bandShare[4]) +
                           static_cast<double>(sf.bandShare[5]);
    const double flatBoost = std::clamp(static_cast<double>(sf.flatness) / 0.12, 0.0, 1.0);
    const double refinedFric = std::clamp(
        0.45 * static_cast<double>(sf.evidence[2]) * (0.25 + 0.75 * flatBoost) +
            0.55 * hiShare * flatBoost,
        0.0, 1.0);
    sf.evidence[2] = static_cast<float>(refinedFric);
    computeRoleAffinities(sf);
}

std::string computeCandidatePoolFingerprint(const SourceIndex& idx) {
    std::vector<const CandidateEntry*> sorted;
    sorted.reserve(idx.candidates.size());
    for (const auto& c : idx.candidates) sorted.push_back(&c);
    std::sort(sorted.begin(), sorted.end(), [](const CandidateEntry* a, const CandidateEntry* b) {
        if (a->id != b->id) return a->id < b->id;
        return a->impactFrame < b->impactFrame;
    });
    std::ostringstream os;
    os << idx.contentFingerprint << "|" << idx.firstSourceFrame << ":" << idx.endSourceFrame << "|"
       << idx.engineHz << "|" << selectionVersionString(idx.selectionVersion) << "|R"
       << idx.effectiveRegions << "|S" << static_cast<std::int64_t>(std::llround(idx.sensitivity * 1000.0));
    for (const auto* c : sorted) {
        os << "|" << c->id << "," << componentKindString(c->componentKind) << ","
           << c->processingVersion << "," << c->binStartFrame << "," << c->impactFrame << ","
           << static_cast<std::int64_t>(std::llround(c->score * 1e5)) << ","
           << static_cast<std::int64_t>(std::llround(c->sourceFeatures.observedMs * 100.0));
        for (float b : c->sourceFeatures.bandShare) {
            os << "," << static_cast<std::int64_t>(std::llround(b * 1e4));
        }
        for (float a : c->sourceFeatures.affinity) {
            os << "," << static_cast<std::int64_t>(std::llround(a * 1e4));
        }
    }
    return "pool-" + core::Sha256::hashString(os.str()).substr(0, 16);
}

namespace {

double residualGain(double p, double sustained) noexcept {
    const double ratio = std::clamp(sustained / (p + 1e-12), 0.0, 1.0);
    return std::sqrt(std::max(0.0, 1.0 - 0.90 * ratio));
}

void ifftRadix2(std::vector<C>& a) {
    for (auto& v : a) v = std::conj(v);
    fftRadix2(a);
    const double inv = 1.0 / static_cast<double>(a.size());
    for (auto& v : a) v = std::conj(v) * inv;
}

} // namespace

ResidualExtractionResult extractResidualWindow(const drum::Channels& pcm, int fs, int hit,
                                               int obsEnd,
                                               const std::vector<drum::Parts>* stnParts) {
    ResidualExtractionResult out;
    if (pcm.empty() || pcm[0].empty() || fs <= 0) {
        out.rejectReason = "empty";
        return out;
    }
    const int chs = static_cast<int>(pcm.size());
    const int n = static_cast<int>(pcm[0].size());
    const int s0 = std::clamp(hit, 0, n);
    const int s1 = std::clamp(obsEnd, s0, n);
    const int obsLen = s1 - s0;
    if (obsLen < std::max(64, fs * 20 / 1000)) {
        out.rejectReason = "too_short";
        return out;
    }

    auto calcRms = [&](const drum::Channels& buf, int lo, int hi) {
        if (hi <= lo) return 0.0;
        double sq = 0.0;
        for (const auto& ch : buf) {
            for (int i = lo; i < hi; ++i) {
                const double v = ch[static_cast<std::size_t>(i)];
                sq += v * v;
            }
        }
        return std::sqrt(sq / static_cast<double>(buf.size() * static_cast<std::size_t>(hi - lo)));
    };
    auto calcHighRatio = [&](const drum::Channels& buf, int lo, int hi) {
        const int len = hi - lo;
        if (len < 32) return 0.0;
        const int win = std::min(len, 2048);
        const auto pwr = computeWindowPowerSpectrum(buf, lo, win, hi, 2048);
        const double binHz = static_cast<double>(fs) / 2048.0;
        double tot = 0.0, hiP = 0.0;
        for (int k = 1; k < static_cast<int>(pwr.size()); ++k) {
            const double hz = static_cast<double>(k) * binHz;
            if (hz > 16000.0) break;
            tot += pwr[static_cast<std::size_t>(k)];
            if (hz >= 1500.0) hiP += pwr[static_cast<std::size_t>(k)];
        }
        return (tot > 1e-18) ? (hiP / tot) : 0.0;
    };

    const double origRms = calcRms(pcm, s0, s1);
    if (origRms < 1e-5) {
        out.rejectReason = "silent_input";
        return out;
    }
    out.highRatioBefore = calcHighRatio(pcm, s0, s1);

    // Step 1: Use STN non-sinusoidal (t + n) first (SOUND-P5.5 B2).
    std::vector<drum::Parts> ownedParts;
    const std::vector<drum::Parts>* partsPtr = stnParts;
    if (!partsPtr || partsPtr->size() < static_cast<std::size_t>(chs) ||
        static_cast<int>((*partsPtr)[0].s.size()) != n) {
        ownedParts = core::ref::split(pcm, fs);
        partsPtr = &ownedParts;
    }
    drum::Channels nonSin(static_cast<std::size_t>(chs), drum::Signal(static_cast<std::size_t>(n), 0.0));
    for (int c = 0; c < chs; ++c) {
        const auto& pt = (*partsPtr)[static_cast<std::size_t>(c)];
        for (int i = 0; i < n; ++i) {
            const auto u = static_cast<std::size_t>(i);
            nonSin[static_cast<std::size_t>(c)][u] = pt.t[u] + pt.n[u];
        }
    }

    // Step 2: Estimate local temporal-median sustained power in STFT domain & apply identical L/R real mask!
    constexpr int kFft = 1024;
    constexpr int kHop = 256;
    constexpr int kBins = kFft / 2 + 1;
    std::vector<double> sqrtHann(kFft, 0.0);
    for (int i = 0; i < kFft; ++i) {
        const double h = 0.5 - 0.5 * std::cos(2.0 * pi * i / kFft);
        sqrtHann[static_cast<std::size_t>(i)] = std::sqrt(std::max(0.0, h));
    }

    const int numFrames = (n >= kFft) ? ((n - kFft) / kHop + 1) : 1;
    drum::Channels resPcm = nonSin;
    if (numFrames >= 5) {
        std::vector<std::vector<std::vector<C>>> spec(
            static_cast<std::size_t>(chs),
            std::vector<std::vector<C>>(static_cast<std::size_t>(numFrames),
                                        std::vector<C>(kBins)));
        std::vector<std::vector<double>> power(static_cast<std::size_t>(numFrames),
                                               std::vector<double>(kBins, 0.0));
        std::vector<C> buf(kFft);
        for (int c = 0; c < chs; ++c) {
            for (int f = 0; f < numFrames; ++f) {
                const int start = f * kHop;
                for (int i = 0; i < kFft; ++i) {
                    const int idx = start + i;
                    const double v = (idx < n) ? nonSin[static_cast<std::size_t>(c)][static_cast<std::size_t>(idx)] : 0.0;
                    buf[static_cast<std::size_t>(i)] = v * sqrtHann[static_cast<std::size_t>(i)];
                }
                fftRadix2(buf);
                for (int k = 0; k < kBins; ++k) {
                    spec[static_cast<std::size_t>(c)][static_cast<std::size_t>(f)][static_cast<std::size_t>(k)] =
                        buf[static_cast<std::size_t>(k)];
                    power[static_cast<std::size_t>(f)][static_cast<std::size_t>(k)] +=
                        std::norm(buf[static_cast<std::size_t>(k)]) / static_cast<double>(chs);
                }
            }
        }

        // Local temporal median across +-5 frames (~58ms) per bin
        std::vector<std::vector<double>> mask(static_cast<std::size_t>(numFrames),
                                              std::vector<double>(kBins, 1.0));
        std::vector<double> scratch;
        scratch.reserve(11);
        for (int k = 1; k < kBins; ++k) {
            for (int f = 0; f < numFrames; ++f) {
                scratch.clear();
                const int lo = std::max(0, f - 5);
                const int hi = std::min(numFrames - 1, f + 5);
                for (int t = lo; t <= hi; ++t) {
                    scratch.push_back(power[static_cast<std::size_t>(t)][static_cast<std::size_t>(k)]);
                }
                const std::size_t mid = scratch.size() / 2;
                std::nth_element(scratch.begin(), scratch.begin() + static_cast<std::ptrdiff_t>(mid),
                                 scratch.end());
                const double sustained = scratch[mid];
                mask[static_cast<std::size_t>(f)][static_cast<std::size_t>(k)] =
                    residualGain(power[static_cast<std::size_t>(f)][static_cast<std::size_t>(k)],
                                 sustained);
            }
        }
        // Smooth mask in time & frequency (3-tap [0.25, 0.5, 0.25]), preserving phase identically on L/R
        std::vector<std::vector<double>> smooth = mask;
        for (int f = 0; f < numFrames; ++f) {
            const int fp = std::max(0, f - 1);
            const int fn = std::min(numFrames - 1, f + 1);
            for (int k = 1; k < kBins - 1; ++k) {
                const double tAvg = 0.25 * mask[static_cast<std::size_t>(fp)][static_cast<std::size_t>(k)] +
                                    0.50 * mask[static_cast<std::size_t>(f)][static_cast<std::size_t>(k)] +
                                    0.25 * mask[static_cast<std::size_t>(fn)][static_cast<std::size_t>(k)];
                const double fAvg = 0.25 * mask[static_cast<std::size_t>(f)][static_cast<std::size_t>(k - 1)] +
                                    0.50 * mask[static_cast<std::size_t>(f)][static_cast<std::size_t>(k)] +
                                    0.25 * mask[static_cast<std::size_t>(f)][static_cast<std::size_t>(k + 1)];
                smooth[static_cast<std::size_t>(f)][static_cast<std::size_t>(k)] = 0.5 * (tAvg + fAvg);
            }
        }

        // Reconstruct with identical L/R real mask
        resPcm.assign(static_cast<std::size_t>(chs), drum::Signal(static_cast<std::size_t>(n), 0.0));
        std::vector<double> normWin(static_cast<std::size_t>(n), 0.0);
        for (int f = 0; f < numFrames; ++f) {
            const int start = f * kHop;
            for (int i = 0; i < kFft && start + i < n; ++i) {
                normWin[static_cast<std::size_t>(start + i)] +=
                    sqrtHann[static_cast<std::size_t>(i)] * sqrtHann[static_cast<std::size_t>(i)];
            }
        }
        for (int c = 0; c < chs; ++c) {
            for (int f = 0; f < numFrames; ++f) {
                const int start = f * kHop;
                for (int k = 0; k < kBins; ++k) {
                    const double g = smooth[static_cast<std::size_t>(f)][static_cast<std::size_t>(k)];
                    buf[static_cast<std::size_t>(k)] =
                        spec[static_cast<std::size_t>(c)][static_cast<std::size_t>(f)][static_cast<std::size_t>(k)] * g;
                }
                for (int k = 1; k < kBins - 1; ++k) {
                    buf[static_cast<std::size_t>(kFft - k)] = std::conj(buf[static_cast<std::size_t>(k)]);
                }
                ifftRadix2(buf);
                for (int i = 0; i < kFft && start + i < n; ++i) {
                    resPcm[static_cast<std::size_t>(c)][static_cast<std::size_t>(start + i)] +=
                        buf[static_cast<std::size_t>(i)].real() * sqrtHann[static_cast<std::size_t>(i)];
                }
            }
            for (int i = 0; i < n; ++i) {
                if (normWin[static_cast<std::size_t>(i)] > 1e-8) {
                    resPcm[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] /=
                        normWin[static_cast<std::size_t>(i)];
                }
            }
        }
    }

    // Step 3: Post-extraction validation (reject weak, constant noise, or near-identical to original)
    const double resRms = calcRms(resPcm, s0, s1);
    out.energyRatio = (resRms * resRms) / (origRms * origRms + 1e-18);
    if (!std::isfinite(resRms) || resRms < 1e-4 || out.energyRatio < 0.0005) {
        out.rejectReason = "too_weak";
        return out;
    }

    double diffSq = 0.0;
    for (int c = 0; c < chs; ++c) {
        for (int i = s0; i < s1; ++i) {
            const double d = pcm[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] -
                             resPcm[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)];
            diffSq += d * d;
        }
    }
    const double diffRms = std::sqrt(diffSq / static_cast<double>(chs * obsLen));
    out.changeRatio = diffRms / (origRms + 1e-12);
    if (out.changeRatio < 0.18) {
        out.rejectReason = "near_identical";
        return out;
    }

    out.highRatioAfter = calcHighRatio(resPcm, s0, s1);
    if (out.highRatioAfter < 0.25 ||
        (out.highRatioAfter < out.highRatioBefore + 0.05 && out.highRatioAfter < 0.45)) {
        out.rejectReason = "no_high_gain";
        return out;
    }

    // Temporal contrast across 10ms slices inside [s0, s1) (rejects constant flat background noise!)
    const int sliceLen = std::max(16, fs / 100);
    std::vector<double> sliceRms;
    for (int p = s0; p + sliceLen / 2 <= s1; p += sliceLen) {
        const int p1 = std::min(s1, p + sliceLen);
        sliceRms.push_back(calcRms(resPcm, p, p1));
    }
    if (sliceRms.size() >= 3) {
        double pk = 0.0;
        for (double v : sliceRms) pk = std::max(pk, v);
        auto sortedR = sliceRms;
        std::nth_element(sortedR.begin(), sortedR.begin() + static_cast<std::ptrdiff_t>(sortedR.size() / 2),
                         sortedR.end());
        const double med = sortedR[sortedR.size() / 2];
        out.temporalContrast = pk / std::max(med, 1e-9);
        if (out.temporalContrast < 1.35) {
            out.rejectReason = "constant_noise";
            return out;
        }
    } else {
        out.temporalContrast = 1.5;
    }

    // Guarantee DSP input contract (finite, |x| <= 1.0) so downstream core::ref::split never throws.
    double peakRes = 0.0;
    for (auto& ch : resPcm) {
        for (double& v : ch) {
            if (!std::isfinite(v)) v = 0.0;
            peakRes = std::max(peakRes, std::abs(v));
        }
    }
    if (peakRes > 0.999) {
        const double g = 0.999 / peakRes;
        for (auto& ch : resPcm) {
            for (double& v : ch) v *= g;
        }
    }

    out.valid = true;
    out.pcm = std::move(resPcm);
    return out;
}

CandidateWindow gatherWindow(const io::SourceReader& reader, const drum::Probe& bin, bool attack) {
    const auto& inf = reader.info();
    const int fs = inf.engineHz;
    const int channels = inf.channels;
    const core::Frame length = inf.engineFrames;
    if ((fs != 44100 && fs != 48000) || (channels != 1 && channels != 2) || length <= 0 ||
        length > core::Frame(fs) * 600 || bin.start < 0 || bin.bin <= 0 || bin.bin > fs / 100 ||
        core::Frame(bin.start) + bin.bin > length) {
        throw core::EngineError(core::ErrorCode::InputInvalid, "Invalid gather window parameters");
    }

    const int pre = fs / 5;
    const int count = fs / 2;
    const core::Frame base = core::Frame(bin.start) - pre;
    const core::Frame lo = std::max<core::Frame>(base, 0);
    const core::Frame hi = std::min(length, base + count);
    const core::Frame want = hi - lo;
    const int dstOffset = static_cast<int>(lo - base);

    drum::Channels pcm(static_cast<std::size_t>(channels),
                       drum::Signal(static_cast<std::size_t>(count), 0.0));
    const core::Frame got = reader.read(lo, want, pcm, dstOffset);
    if (got != want) {
        throw core::EngineError(core::ErrorCode::ReadShort, "Short read during gatherWindow");
    }

    drum::Probe localBin = bin;
    localBin.start = pre;
    const int hit =
        attack ? core::ref::refine(pcm[0],
                                   channels == 2 ? drum::View(pcm[1]) : drum::View{}, localBin)
               : pre;

    CandidateWindow w;
    w.pcm = std::move(pcm);
    w.base = base;
    w.hit = hit;
    w.zeroPadHeadFrames = dstOffset;
    w.zeroPadTailFrames = count - (dstOffset + static_cast<int>(want));
    return w;
}

TimbreFeatures computeTimbreFeatures(const drum::Channels& pcm, int fs, int onset, int length) {
    TimbreFeatures out;
    if (pcm.empty() || fs <= 0 || length <= 0) return out;
    constexpr int kFft = 512;
    const int bins = kFft / 2 + 1;
    std::vector<double> powerSum(static_cast<std::size_t>(bins), 0.0);
    std::vector<C> buf(kFft);
    const int hop = 128;
    const int start = std::max(0, onset);
    const int end = std::min(static_cast<int>(pcm[0].size()), start + length);
    int frames = 0;

    for (int pos = start; pos < end; pos += hop) {
        for (std::size_t c = 0; c < pcm.size(); ++c) {
            for (int i = 0; i < kFft; ++i) {
                const double win = 0.5 - 0.5 * std::cos(2.0 * pi * i / kFft);
                const int idx = pos + i;
                const double s = (idx >= 0 && idx < end) ? pcm[c][static_cast<std::size_t>(idx)] : 0.0;
                buf[static_cast<std::size_t>(i)] = s * win;
            }
            fftRadix2(buf);
            for (int k = 0; k < bins; ++k) {
                powerSum[static_cast<std::size_t>(k)] += std::norm(buf[static_cast<std::size_t>(k)]);
            }
        }
        ++frames;
        if (pos + kFft >= end && frames > 0) break;
    }

    double totalPower = 0.0;
    double weightedHz = 0.0;
    double logSum = 0.0;
    int activeBins = 0;
    constexpr double eps = 1e-18;

    for (int k = 1; k < bins; ++k) {
        const double p = powerSum[static_cast<std::size_t>(k)];
        const double hz = static_cast<double>(k) * static_cast<double>(fs) / static_cast<double>(kFft);
        totalPower += p;
        weightedHz += p * hz;
        out.bandEnergy[static_cast<std::size_t>(bandIndexForHz(hz))] += p;
        logSum += std::log(p + eps);
        ++activeBins;
    }

    if (totalPower > eps && activeBins > 0) {
        for (double& e : out.bandEnergy) e /= totalPower;
        out.spectralCentroidHz = weightedHz / totalPower;
        const double geomMean = std::exp(logSum / static_cast<double>(activeBins));
        const double arithMean = totalPower / static_cast<double>(activeBins);
        out.spectralFlatness = std::clamp(geomMean / (arithMean + eps), 0.0, 1.0);
    }
    return out;
}

double timbreDistance(const TimbreFeatures& a, const TimbreFeatures& b) noexcept {
    double dot = 0.0;
    double na = 0.0;
    double nb = 0.0;
    for (int i = 0; i < 4; ++i) {
        dot += a.bandEnergy[i] * b.bandEnergy[i];
        na += a.bandEnergy[i] * a.bandEnergy[i];
        nb += b.bandEnergy[i] * b.bandEnergy[i];
    }
    const double bandDist = (na > 0.0 && nb > 0.0) ? (1.0 - dot / std::sqrt(na * nb)) : 1.0;
    const double centDist = std::abs(a.spectralCentroidHz - b.spectralCentroidHz) / 10000.0;
    const double flatDist = std::abs(a.spectralFlatness - b.spectralFlatness);
    return std::clamp(0.55 * bandDist + 0.30 * centDist + 0.15 * flatDist, 0.0, 1.0);
}

// Fine pairwise distance between two SourceFeatures (SOUND-P1 §5.2).
double sourceFeatureDistance(const SourceFeatures& a, const SourceFeatures& b) noexcept {
    if (!a.hasDetailedFeatures || !b.hasDetailedFeatures) return 1.0;
    double num = 0.0;
    double den = 0.0;

    // 1. 6-band L1/2 (35%)
    double bandL1 = 0.0;
    double sumA = 0.0, sumB = 0.0;
    for (std::size_t k = 0; k < 6; ++k) {
        sumA += a.bandShare[k];
        sumB += b.bandShare[k];
        bandL1 += std::abs(static_cast<double>(a.bandShare[k]) - static_cast<double>(b.bandShare[k]));
    }
    if (sumA > 1e-4 && sumB > 1e-4) {
        num += 0.35 * std::clamp(0.5 * bandL1, 0.0, 1.0);
        den += 0.35;
    }

    // 2. earlyRatio diff (15%)
    if (a.observedMs >= 10.0f && b.observedMs >= 10.0f) {
        num += 0.15 * std::clamp(std::abs(static_cast<double>(a.earlyRatio) - static_cast<double>(b.earlyRatio)), 0.0, 1.0);
        den += 0.15;
    }

    // 3. flatness diff (15%)
    if (sumA > 1e-4 && sumB > 1e-4) {
        num += 0.15 * std::clamp(std::abs(static_cast<double>(a.flatness) - static_cast<double>(b.flatness)), 0.0, 1.0);
        den += 0.15;
    }

    // 4. periodicity diff (10%)
    if (a.periodicityValid && b.periodicityValid) {
        num += 0.10 * std::clamp(std::abs(static_cast<double>(a.periodicity) - static_cast<double>(b.periodicity)), 0.0, 1.0);
        den += 0.10;
    }

    // 5. decay relative diff (15%) — only across bands measured in both!
    double decaySum = 0.0;
    int decayCnt = 0;
    for (std::size_t k = 0; k < 4; ++k) {
        if (a.decayValid[k] && b.decayValid[k] && a.decayMeasured[k] && b.decayMeasured[k]) {
            const double da = static_cast<double>(a.decayMs[k]);
            const double db = static_cast<double>(b.decayMs[k]);
            decaySum += std::abs(da - db) / std::max({da, db, 1.0});
            ++decayCnt;
        }
    }
    if (decayCnt > 0) {
        num += 0.15 * std::clamp(decaySum / static_cast<double>(decayCnt), 0.0, 1.0);
        den += 0.15;
    }

    // 6. evidence mean absolute diff (10%)
    double evSum = 0.0;
    for (std::size_t k = 0; k < 5; ++k) {
        evSum += std::abs(static_cast<double>(a.evidence[k]) - static_cast<double>(b.evidence[k]));
    }
    num += 0.10 * std::clamp(evSum / 5.0, 0.0, 1.0);
    den += 0.10;

    // Insufficient comparable evidence must NOT be treated as identical!
    if (den < 0.35) return 1.0;
    return std::clamp(num / den, 0.0, 1.0);
}

BaseSourceScan scanBaseSource(const io::SourceReader& reader, core::CancelToken* cancel,
                              core::Frame blockSize) {
    const auto& inf = reader.info();
    const auto t0 = Clock::now();

    const core::Frame kBlock = std::max<core::Frame>(1, blockSize);
    drum::Scan scan(inf.engineHz);
    StreamingBandTracker tracker(inf.engineHz, inf.channels);

    const std::size_t estBins = static_cast<std::size_t>(
        (inf.engineFrames + inf.engineHz / 100) / std::max(1, inf.engineHz / 100));
    std::vector<drum::Probe> probes;
    std::vector<CoarseBin> coarse;
    probes.reserve(estBins);
    coarse.reserve(estBins);

    drum::Channels block(static_cast<std::size_t>(inf.channels),
                         drum::Signal(static_cast<std::size_t>(kBlock), 0.0));

    for (core::Frame off = 0; off < inf.engineFrames; off += kBlock) {
        if (cancel) cancel->throwIfCancelled();
        const core::Frame take = std::min(kBlock, inf.engineFrames - off);
        const core::Frame got = reader.read(off, take, block, 0);
        if (got != take) {
            throw core::EngineError(core::ErrorCode::ReadShort, "Short read during scanBaseSource");
        }
        const auto left = drum::View(block[0]).first(static_cast<std::size_t>(take));
        const auto right = (inf.channels == 2)
                               ? drum::View(block[1]).first(static_cast<std::size_t>(take))
                               : drum::View{};
        scan.push(left, right, probes);
        tracker.push(left, right, coarse);
    }
    scan.finish(probes);
    tracker.finish(coarse);

    double maxRms = 0.0;
    for (const auto& p : probes) maxRms = std::max(maxRms, p.rms);
    const double globalFloor = std::max(1e-5, maxRms * 0.01);

    // Normalize coarse band distributions, estimate ~1s 20th-percentile local noise floor (P5.5 B2),
    // and compute positive flux on valid & quiet-signal adjacent bins.
    const std::size_t n = std::min(probes.size(), coarse.size());
    coarse.resize(n);

    // Local ~1s (100 bins) 20th-percentile valid RMS floor (computed per 10-bin block for O(N) speed).
    std::vector<float> localFloors(n, 0.0f);
    std::vector<double> winRms;
    winRms.reserve(101);
    for (std::size_t blk = 0; blk < n; blk += 10) {
        const std::size_t center = std::min(n - 1, blk + 5);
        const std::size_t lo = (center > 50) ? (center - 50) : 0;
        const std::size_t hi = std::min(n, center + 51);
        winRms.clear();
        for (std::size_t j = lo; j < hi; ++j) {
            if (probes[j].rms > 1e-6) winRms.push_back(probes[j].rms);
        }
        float floorVal = 0.0f;
        if (!winRms.empty()) {
            const std::size_t idx20 = static_cast<std::size_t>(winRms.size() * 20 / 100);
            std::nth_element(winRms.begin(), winRms.begin() + static_cast<std::ptrdiff_t>(idx20),
                             winRms.end());
            floorVal = static_cast<float>(winRms[idx20]);
        }
        for (std::size_t j = blk; j < std::min(n, blk + 10); ++j) localFloors[j] = floorVal;
    }

    for (std::size_t i = 0; i < n; ++i) {
        auto& cb = coarse[i];
        cb.localNoiseFloorRms = localFloors[i];
        const bool valid = (probes[i].rms >= globalFloor && cb.totalBandPower > 1e-18f);
        // Quiet-region path (B2): >= +6 dB (2x) above ~1s 20th-percentile floor, RMS > 1e-5, not edge click!
        const bool notEdge = (i >= 2 && i + 2 < n);
        const bool quiet = (!valid && notEdge && probes[i].rms > 1e-5 &&
                            probes[i].rms >= static_cast<double>(cb.localNoiseFloorRms) * 2.0 &&
                            cb.totalBandPower > 1e-18f);
        cb.validSignal = valid ? 1u : 0u;
        cb.quietSignal = quiet ? 1u : 0u;
        if (valid || quiet) {
            for (std::size_t b = 0; b < 6; ++b) {
                cb.bandShare[b] = cb.bandEnergy[b] / cb.totalBandPower;
            }
            cb.brightRatio = cb.bandShare[3] + cb.bandShare[4] + cb.bandShare[5];
        } else {
            cb.bandShare.fill(0.0f);
            cb.brightRatio = 0.0f;
        }
        const bool prevActive = (i > 0) && (coarse[i - 1].validSignal || coarse[i - 1].quietSignal);
        if (i > 0 && (cb.validSignal || cb.quietSignal) && prevActive) {
            cb.spectralFlux = static_cast<float>(positiveFlux(coarse[i - 1].bandShare, cb.bandShare));
            double var = 0.0;
            for (std::size_t b = 0; b < 6; ++b) {
                var += std::abs(static_cast<double>(cb.bandShare[b]) -
                                static_cast<double>(coarse[i - 1].bandShare[b]));
            }
            cb.bandVariation = static_cast<float>(std::clamp(0.5 * var, 0.0, 1.0));
        }
    }

    // Identify fixed scan-level strong attacks (independent of sensitivity/selection!) for P1.2 truncation.
    // Guard against 10ms-bin phase ripple on steady low-frequency tones (e.g. 60Hz sine has period 16.7ms).
    std::vector<int> strongAttacks;
    for (std::size_t i = 0; i < n; ++i) {
        const auto& p = probes[i];
        if (p.rms < globalFloor) continue;
        const double rise = (p.rms > 0.0) ? (p.novelty / p.rms) : 0.0;
        double prev2Avg = 0.0;
        int prevCnt = 0;
        for (int k = std::max(0, static_cast<int>(i) - 2); k < static_cast<int>(i); ++k) {
            prev2Avg += probes[static_cast<std::size_t>(k)].rms;
            ++prevCnt;
        }
        if (prevCnt > 0) prev2Avg /= static_cast<double>(prevCnt);
        const bool realJump =
            (i == 0) ? (p.crest >= 2.0)
                     : (rise >= 0.25 && ((p.rms >= prev2Avg * 1.25) || (p.crest >= 2.2 && rise >= 0.30)));
        if (!realJump) continue;
        const bool localPeak =
            (i == 0 || probes[i - 1].rms <= 0.0 || (probes[i - 1].novelty / probes[i - 1].rms) <= rise) &&
            (i + 1 >= n || probes[i + 1].rms <= 0.0 || (probes[i + 1].novelty / probes[i + 1].rms) < rise);
        if (localPeak) {
            if (strongAttacks.empty() || static_cast<int>(i) - strongAttacks.back() >= 3) {
                strongAttacks.push_back(static_cast<int>(i));
            }
        }
    }

    BaseSourceScan out;
    out.contentFingerprint = inf.contentFingerprint;
    out.firstSourceFrame = inf.firstSourceFrame;
    out.endSourceFrame = inf.endSourceFrame;
    out.decodedOrigin = inf.decodedOrigin;
    out.sourceHz = inf.sourceHz;
    out.engineHz = inf.engineHz;
    out.channels = inf.channels;
    out.engineFrames = inf.engineFrames;
    out.silent = (maxRms <= 1e-10);
    out.globalMaxRms = maxRms;
    out.scanMs = elapsedMs(t0, Clock::now());
    out.probes = std::move(probes);
    out.coarse = std::move(coarse);
    out.strongAttackBins = std::move(strongAttacks);
    return out;
}

namespace {

MeasuredCandidate measureWindowPcm(const CandidateWindow& win, int fs, const BaseSourceScan& base,
                                   const std::array<float, 5>& coarseEvidence,
                                   std::uint8_t evidenceMask) {
    MeasuredCandidate mc;
    mc.impactFrame = win.base + win.hit;
    mc.timbre = computeTimbreFeatures(win.pcm, fs, win.hit, fs / 10);

    SourceFeatures sf;
    sf.evidence = coarseEvidence;
    sf.evidenceMask = evidenceMask;
    sf.hasDetailedFeatures = true;

    const int pcmLen = static_cast<int>(win.pcm[0].size());
    const int validEnd = std::max(0, pcmLen - win.zeroPadTailFrames);
    const int validStart = std::max(0, win.zeroPadHeadFrames);

    // Find next fixed scan-level strong attack strictly after this hit (> 15ms later).
    const core::Frame minNextFrame = mc.impactFrame + std::max<core::Frame>(1, fs * 15 / 1000);
    int obsEnd = validEnd;
    sf.truncationReason = (win.zeroPadTailFrames > 0) ? "range_end" : "window_limit";

    for (int atkBin : base.strongAttackBins) {
        if (atkBin < 0 || atkBin >= static_cast<int>(base.probes.size())) continue;
        const core::Frame atkFrame = base.probes[static_cast<std::size_t>(atkBin)].start;
        if (atkFrame >= minNextFrame) {
            const core::Frame localAtk = atkFrame - win.base;
            if (localAtk < obsEnd) {
                obsEnd = static_cast<int>(localAtk);
                sf.truncationReason = "next_attack";
            }
            break;
        }
    }
    obsEnd = std::clamp(obsEnd, win.hit, validEnd);
    const int obsFrames = std::max(0, obsEnd - win.hit);
    sf.observedMs = static_cast<float>(1000.0 * static_cast<double>(obsFrames) / static_cast<double>(fs));

    // Helper: accumulate 6-band share capped at 16 kHz (44.1/48 kHz parity!) + centroid + flatness.
    auto extractSpectralMetrics = [&](const std::vector<double>& power, int fftSize,
                                      std::array<float, 6>& outBand6,
                                      float& outCentroid, float& outFlatness,
                                      float* outLow40to90, float* outLow90to180,
                                      float* outLow180to500) {
        static constexpr std::array<double, 7> kEdges6{0.0, 180.0, 500.0, 1500.0, 3500.0, 8000.0, 16000.0};
        const double binHz = static_cast<double>(fs) / static_cast<double>(fftSize);
        const int bins = fftSize / 2 + 1;
        std::array<double, 6> b6{};
        double total16k = 0.0;
        double weightedHz = 0.0;
        double logSum = 0.0;
        int activeBins = 0;
        double e40_90 = 0.0, e90_180 = 0.0, e180_500 = 0.0;
        constexpr double eps = 1e-24;

        for (int k = 1; k < bins; ++k) {
            const double centerHz = static_cast<double>(k) * binHz;
            const double binLo = std::max(0.0, centerHz - 0.5 * binHz);
            const double binHi = centerHz + 0.5 * binHz;
            if (binLo >= 16000.0) break;
            const double p = power[static_cast<std::size_t>(k)];
            const double frac16k = overlapFraction(binLo, binHi, 0.0, 16000.0);
            const double p16 = p * frac16k;
            total16k += p16;
            weightedHz += p16 * std::min(centerHz, 16000.0);
            logSum += std::log(p16 + eps);
            ++activeBins;

            for (std::size_t b = 0; b < 6; ++b) {
                const double f = overlapFraction(binLo, binHi, kEdges6[b], kEdges6[b + 1]);
                if (f > 0.0) b6[b] += p * f;
            }
            if (outLow40to90) e40_90 += p * overlapFraction(binLo, binHi, 40.0, 90.0);
            if (outLow90to180) e90_180 += p * overlapFraction(binLo, binHi, 90.0, 180.0);
            if (outLow180to500) e180_500 += p * overlapFraction(binLo, binHi, 180.0, 500.0);
        }

        if (total16k > 1e-18 && activeBins > 0) {
            double sum6 = 0.0;
            for (double v : b6) sum6 += v;
            if (sum6 > 1e-18) {
                for (std::size_t b = 0; b < 6; ++b) outBand6[b] = static_cast<float>(b6[b] / sum6);
            }
            outCentroid = static_cast<float>(weightedHz / total16k);
            const double geom = std::exp(logSum / static_cast<double>(activeBins));
            const double arith = total16k / static_cast<double>(activeBins);
            outFlatness = static_cast<float>(std::clamp(geom / (arith + eps), 0.0, 1.0));
            if (outLow40to90) *outLow40to90 = static_cast<float>(e40_90 / total16k);
            if (outLow90to180) *outLow90to180 = static_cast<float>(e90_180 / total16k);
            if (outLow180to500) *outLow180to500 = static_cast<float>(e180_500 / total16k);
        }
    };

    // --- Resolution 1: ~5ms / FFT 256 (centered on hit) + earlyRatio ---
    {
        const int len5 = std::max(16, static_cast<int>(std::llround(fs * 0.005)));
        const int start5 = std::max(validStart, win.hit - len5 / 2);
        const int avail5 = std::min(len5, std::max(0, obsEnd - start5));
        if (avail5 >= 8) {
            sf.usedWindowMask |= (1u << 0);
            const auto p256 = computeWindowPowerSpectrum(win.pcm, start5, avail5, obsEnd, 256);
            extractSpectralMetrics(p256, 256, sf.bandShare, sf.centroidHz, sf.flatness,
                                   nullptr, nullptr, nullptr);
        }
        const int earlyEnd = std::min(obsEnd, win.hit + std::max(1, static_cast<int>(std::llround(fs * 0.020))));
        double eEarly = 0.0, eTotal = 0.0;
        for (const auto& ch : win.pcm) {
            for (int i = win.hit; i < obsEnd; ++i) {
                const double v = ch[static_cast<std::size_t>(i)];
                const double sq = v * v;
                eTotal += sq;
                if (i < earlyEnd) eEarly += sq;
            }
        }
        sf.earlyRatio = (eTotal > 1e-18) ? static_cast<float>(std::clamp(eEarly / eTotal, 0.0, 1.0)) : 0.0f;
    }

    // --- Resolution 2: ~10ms / FFT 512 (5ms hop over [hit, obsEnd)) -> T20 decay & lowStability ---
    {
        const int len10 = std::max(32, static_cast<int>(std::llround(fs * 0.010)));
        const int hop = std::max(1, fs / 200);
        const double hopMs = 1000.0 * static_cast<double>(hop) / static_cast<double>(fs);
        if (obsFrames >= 16) {
            sf.usedWindowMask |= (1u << 1);
            std::vector<std::array<double, 4>> bandRows;
            std::vector<double> lowShares;
            std::array<double, 4> peaks{};
            std::array<std::size_t, 4> peakIdx{};

            for (int c = win.hit; c < obsEnd; c += hop) {
                const int s0 = std::max(validStart, c - len10 / 2);
                const int avail = std::min(len10, std::max(0, obsEnd - s0));
                if (avail < 8) break;
                const auto p512 = computeWindowPowerSpectrum(win.pcm, s0, avail, obsEnd, 512);
                std::array<double, 4> row{};
                double rowSum = 0.0;
                const double binHz = static_cast<double>(fs) / 512.0;
                for (int k = 1; k <= 256; ++k) {
                    const double hz = static_cast<double>(k) * binHz;
                    if (hz > 16000.0) break;
                    const double pw = p512[static_cast<std::size_t>(k)];
                    row[static_cast<std::size_t>(bandIndexForHz(hz))] += pw;
                    rowSum += pw;
                }
                const std::size_t idx = bandRows.size();
                bandRows.push_back(row);
                for (std::size_t b = 0; b < 4; ++b) {
                    if (row[b] > peaks[b]) {
                        peaks[b] = row[b];
                        peakIdx[b] = idx;
                    }
                }
                if (rowSum > 1e-14) {
                    lowShares.push_back(row[0] / rowSum);
                }
            }

            double maxPeakAll = 0.0;
            for (double pk : peaks) maxPeakAll = std::max(maxPeakAll, pk);
            const double bandFloor = std::max(1e-16, maxPeakAll * 1e-4);
            for (std::size_t b = 0; b < 4; ++b) {
                if (peaks[b] <= bandFloor) {
                    sf.decayValid[b] = false;
                    sf.decayMeasured[b] = false;
                    sf.decayMs[b] = 0.0f;
                    continue;
                }
                sf.decayValid[b] = true;
                bool reached = false;
                for (std::size_t n = peakIdx[b] + 1; n < bandRows.size(); ++n) {
                    if (bandRows[n][b] <= peaks[b] * 0.01) {
                        sf.decayMeasured[b] = true;
                        sf.decayMs[b] = static_cast<float>(static_cast<double>(n - peakIdx[b]) * hopMs);
                        reached = true;
                        break;
                    }
                }
                if (!reached) {
                    sf.decayMeasured[b] = false;
                    const double lowerBound =
                        (bandRows.size() > peakIdx[b] + 1)
                            ? static_cast<double>(bandRows.size() - 1 - peakIdx[b]) * hopMs
                            : 0.0;
                    sf.decayMs[b] = static_cast<float>(lowerBound);
                }
            }

            if (lowShares.size() >= 2 && peaks[0] > bandFloor) {
                double deltaSum = 0.0;
                for (std::size_t i = 1; i < lowShares.size(); ++i) {
                    deltaSum += std::abs(lowShares[i] - lowShares[i - 1]);
                }
                const double meanDelta = deltaSum / static_cast<double>(lowShares.size() - 1);
                sf.lowStability = static_cast<float>(1.0 - std::clamp(meanDelta, 0.0, 1.0));
                sf.lowStabilityValid = true;
            }
        }
    }

    // --- Resolution 3: ~40ms / FFT 2048 ---
    {
        const int len40 = static_cast<int>(std::llround(fs * 0.040));
        if (obsFrames * 4 >= len40 * 3) {
            const int useLen = std::min(len40, obsFrames);
            sf.usedWindowMask |= (1u << 2);
            const auto p2048 = computeWindowPowerSpectrum(win.pcm, win.hit, useLen, obsEnd, 2048);
            extractSpectralMetrics(p2048, 2048, sf.bandShare, sf.centroidHz, sf.flatness,
                                   &sf.low40to90, &sf.low90to180, &sf.low180to500);
        }
    }

    // --- Resolution 4: ~80ms / FFT 4096 + Periodicity ---
    {
        const int len80 = static_cast<int>(std::llround(fs * 0.080));
        if (obsFrames * 4 >= len80 * 3) {
            const int useLen = std::min(len80, obsFrames);
            sf.usedWindowMask |= (1u << 3);
            const auto p4096 = computeWindowPowerSpectrum(win.pcm, win.hit, useLen, obsEnd, 4096);
            std::array<float, 6> tmpBand{};
            float tmpCent = 0.0f, tmpFlat = 0.0f;
            extractSpectralMetrics(p4096, 4096, tmpBand, tmpCent, tmpFlat,
                                   &sf.low40to90, &sf.low90to180, &sf.low180to500);
            sf.longWindowValid = true;
        }

        const int acLen = std::min(obsFrames, static_cast<int>(std::llround(fs * 0.080)));
        const int minLag = std::max(1, fs / 1000);
        const int maxLag = std::min(acLen / 2, fs / 50);
        if (acLen >= minLag * 3 && maxLag >= minLag) {
            std::vector<std::vector<double>> centered(win.pcm.size(), std::vector<double>(static_cast<std::size_t>(acLen), 0.0));
            double totalEnergy = 0.0;
            for (std::size_t c = 0; c < win.pcm.size(); ++c) {
                double mean = 0.0;
                for (int i = 0; i < acLen; ++i) mean += win.pcm[c][static_cast<std::size_t>(win.hit + i)];
                mean /= static_cast<double>(acLen);
                for (int i = 0; i < acLen; ++i) {
                    const double v = win.pcm[c][static_cast<std::size_t>(win.hit + i)] - mean;
                    centered[c][static_cast<std::size_t>(i)] = v;
                    totalEnergy += v * v;
                }
            }
            if (totalEnergy > 1e-12) {
                double bestCorr = 0.0;
                bool anyLag = false;
                for (int lag = minLag; lag <= maxLag; ++lag) {
                    const int overlap = acLen - lag;
                    if (overlap < 2 * lag) continue;
                    double num = 0.0, e0 = 0.0, e1 = 0.0;
                    for (std::size_t c = 0; c < centered.size(); ++c) {
                        const auto& s = centered[c];
                        for (int i = 0; i < overlap; ++i) {
                            const double a = s[static_cast<std::size_t>(i)];
                            const double b = s[static_cast<std::size_t>(i + lag)];
                            num += a * b;
                            e0 += a * a;
                            e1 += b * b;
                        }
                    }
                    if (e0 > 1e-14 && e1 > 1e-14) {
                        const double r = num / std::sqrt(e0 * e1);
                        if (r > bestCorr) bestCorr = r;
                        anyLag = true;
                    }
                }
                if (anyLag) {
                    sf.periodicity = static_cast<float>(std::clamp(bestCorr, 0.0, 1.0));
                    sf.periodicityValid = true;
                }
            }
        }
    }

    // --- Resolution 5: ~160ms / FFT 8192 ---
    {
        const int len160 = static_cast<int>(std::llround(fs * 0.160));
        if (obsFrames * 4 >= len160 * 3) {
            const int useLen = std::min(len160, obsFrames);
            sf.usedWindowMask |= (1u << 4);
            const auto p8192 = computeWindowPowerSpectrum(win.pcm, win.hit, useLen, obsEnd, 8192);
            std::array<float, 6> tmpBand{};
            float tmpCent = 0.0f, tmpFlat = 0.0f;
            extractSpectralMetrics(p8192, 8192, tmpBand, tmpCent, tmpFlat,
                                   &sf.low40to90, &sf.low90to180, &sf.low180to500);
            sf.longWindowValid = true;
        }
    }

    // --- Stereo correlation ---
    if (win.pcm.size() == 2 && obsFrames >= 4) {
        double dot = 0.0, eL = 0.0, eR = 0.0;
        for (int i = win.hit; i < obsEnd; ++i) {
            const double l = win.pcm[0][static_cast<std::size_t>(i)];
            const double r = win.pcm[1][static_cast<std::size_t>(i)];
            dot += l * r;
            eL += l * l;
            eR += r * r;
        }
        if (eL > 1e-12 && eR > 1e-12) {
            sf.stereoCorr = static_cast<float>(std::clamp(dot / std::sqrt(eL * eR), -1.0, 1.0));
            sf.stereoValid = true;
        }
    }

    finalizeSourceFeatures(sf, coarseEvidence, evidenceMask);
    mc.sourceFeatures = std::move(sf);
    return mc;
}

} // namespace

MeasuredCandidate measureSourceCandidate(const io::SourceReader& reader,
                                         const BaseSourceScan& base,
                                         const drum::Probe& probe,
                                         bool attack,
                                         const std::array<float, 5>& coarseEvidence,
                                         std::uint8_t evidenceMask) {
    const auto win = gatherWindow(reader, probe, attack);
    return measureWindowPcm(win, reader.info().engineHz, base, coarseEvidence, evidenceMask);
}

SourceIndex selectFromBaseScan(const io::SourceReader& reader,
                               std::shared_ptr<const BaseSourceScan> base,
                               const IndexOptions& opts,
                               core::CancelToken* cancel,
                               const FeatureProviderFn& featureProvider) {
    const auto tSelect0 = Clock::now();
    const auto& inf = reader.info();

    SourceIndex idx;
    idx.contentFingerprint = base->contentFingerprint;
    idx.firstSourceFrame = base->firstSourceFrame;
    idx.endSourceFrame = base->endSourceFrame;
    idx.sourceHz = base->sourceHz;
    idx.engineHz = base->engineHz;
    idx.channels = base->channels;
    idx.engineFrames = base->engineFrames;
    idx.decodedOrigin = base->decodedOrigin;
    idx.silent = base->silent;
    idx.scanMs = base->scanMs;
    idx.probes = base->probes;
    idx.baseScan = base;
    idx.selectionVersion = opts.selection;
    idx.requestedRegions = std::clamp(opts.regions, 1, 64);

    if (base->silent || base->probes.empty()) {
        return idx;
    }

    // Legacy P0 comparison path (SP1-01)
    if (opts.selection == SelectionVersion::LegacyV0) {
        const auto ts0 = Clock::now();
        idx.candidates = selectCandidatesLegacy(reader, base->probes, opts);
        idx.effectiveRegions = idx.requestedRegions;
        idx.sensitivity = std::clamp(opts.sensitivity, 0.0, 100.0);
        idx.hasProtectedIds = !opts.protectedCandidateIds.empty();
        idx.coarseBudget = idx.effectiveRegions * 2;
        idx.detailBudget = idx.effectiveRegions * 2;
        idx.coarseCount = static_cast<int>(idx.candidates.size());
        idx.detailedCount = static_cast<int>(idx.candidates.size());
        idx.candidatePoolFingerprint = computeCandidatePoolFingerprint(idx);
        idx.shortlistMs = elapsedMs(ts0, Clock::now());
        idx.selectMs = idx.shortlistMs;
        return idx;
    }

    // --- SOUND-P1 multi-v1 / SOUND-P5.5 multi-v2 path ---
    const bool isMultiV2 = (opts.selection == SelectionVersion::MultiV2);
    const int effRegions = std::clamp(opts.regions, 1, 12);
    const int coarseBudget = std::min(96, 8 * effRegions);
    const int baseDetailBudget = std::min(24, 2 * effRegions);
    const int maxDetailBudget = isMultiV2 ? std::min(48, 4 * effRegions) : baseDetailBudget;
    int detailBudget = baseDetailBudget;
    idx.effectiveRegions = effRegions;
    idx.coarseBudget = coarseBudget;
    idx.detailBudget = maxDetailBudget;

    const double sens = std::clamp(opts.sensitivity, 0.0, 100.0);
    idx.sensitivity = sens;
    idx.hasProtectedIds = !opts.protectedCandidateIds.empty();
    const double s = sens / 100.0;
    const double riseMin = 0.30 - 0.24 * s;  // 0.18 at s=0.50 (matches AN-04!)
    const double fluxMin = 0.35 - 0.25 * s;  // 0.225 at s=0.50
    const double globalFloor = std::max(1e-5, base->globalMaxRms * 0.01);

    const int count = static_cast<int>(base->probes.size());
    const int binLen = std::max(1, inf.engineHz / 100);
    const int minOverlapFrames = 5 * binLen; // 50ms overlap suppression

    // Precompute per-region floor
    std::vector<double> regionFloor(static_cast<std::size_t>(effRegions), globalFloor);
    for (int r = 0; r < effRegions; ++r) {
        const int r0 = r * count / effRegions;
        const int r1 = (r + 1) * count / effRegions;
        double rMax = 0.0;
        for (int i = r0; i < r1; ++i) rMax = std::max(rMax, base->probes[static_cast<std::size_t>(i)].rms);
        regionFloor[static_cast<std::size_t>(r)] = std::max(globalFloor, rMax * 0.01);
    }

    auto regionOf = [&](int binIdx) {
        if (count <= 0) return 0;
        return std::clamp(binIdx * effRegions / count, 0, effRegions - 1);
    };

    // Helper: average 6-band distribution over [lo..hi] inclusive (only valid bins).
    auto avgBandDist = [&](int lo, int hi, std::array<float, 6>& outDist, double& outMeanRms) -> bool {
        outDist.fill(0.0f);
        outMeanRms = 0.0;
        int cnt = 0;
        for (int j = std::max(0, lo); j <= std::min(count - 1, hi); ++j) {
            const auto& cb = base->coarse[static_cast<std::size_t>(j)];
            const auto& pr = base->probes[static_cast<std::size_t>(j)];
            if (!cb.validSignal || pr.rms < regionFloor[static_cast<std::size_t>(regionOf(j))]) continue;
            for (std::size_t b = 0; b < 6; ++b) outDist[b] += cb.bandShare[b];
            outMeanRms += pr.rms;
            ++cnt;
        }
        if (cnt == 0) return false;
        outMeanRms /= static_cast<double>(cnt);
        float sum = 0.0f;
        for (float& v : outDist) { v /= static_cast<float>(cnt); sum += v; }
        if (sum <= 1e-6f) return false;
        for (float& v : outDist) v /= sum;
        return true;
    };

    // Compute per-bin 5-path scores in a single pass over probes/coarse!
    std::vector<double> rawAttack(static_cast<std::size_t>(count), 0.0);
    std::vector<double> rawTrans(static_cast<std::size_t>(count), 0.0);
    std::vector<CoarseCand> mergedBins;
    std::unordered_map<int, std::size_t> binToCand;

    auto addPathHit = [&](int i, int pathIdx, double scoreVal) {
        auto it = binToCand.find(i);
        if (it == binToCand.end()) {
            CoarseCand cc;
            cc.binIndex = i;
            cc.region = regionOf(i);
            binToCand[i] = mergedBins.size();
            mergedBins.push_back(cc);
            it = binToCand.find(i);
        }
        auto& cc = mergedBins[it->second];
        cc.evidenceMask |= static_cast<std::uint8_t>(1u << pathIdx);
        cc.evidence[static_cast<std::size_t>(pathIdx)] =
            std::max(cc.evidence[static_cast<std::size_t>(pathIdx)],
                     static_cast<float>(std::clamp(scoreVal, 0.0, 1.0)));
        if (pathIdx == 0) cc.attack = true;
    };

    // Pass A: raw attack & transition flux arrays for local-peak suppression
    for (int i = 0; i < count; ++i) {
        const auto& p = base->probes[static_cast<std::size_t>(i)];
        const double rf = regionFloor[static_cast<std::size_t>(regionOf(i))];
        if (p.rms < rf) {
            if (opts.collectDiagnostics) ++idx.diagnostics.rejectedBelowFloor;
            continue;
        }
        // Path 0: Attack raw score (suppress 10ms-bin phase ripple on steady low-frequency tones!)
        const double rise = p.novelty / p.rms;
        double prev2Avg = 0.0;
        int prevCnt = 0;
        for (int k = std::max(0, i - 2); k < i; ++k) {
            prev2Avg += base->probes[static_cast<std::size_t>(k)].rms;
            ++prevCnt;
        }
        if (prevCnt > 0) prev2Avg /= static_cast<double>(prevCnt);
        const bool firstOk = (i > 0) || (p.crest >= 2.0) ||
                             (i + 1 < count && base->probes[static_cast<std::size_t>(i + 1)].rms < p.rms * 0.75);
        const bool notSteadyRipple =
            (i == 0) || (p.rms >= prev2Avg * (1.18 - 0.08 * s)) || (p.crest >= 2.1);
        if (rise >= riseMin && firstOk && notSteadyRipple) {
            const double bandBoost = (i > 0 && base->coarse[static_cast<std::size_t>(i)].validSignal)
                                         ? std::clamp(static_cast<double>(base->coarse[static_cast<std::size_t>(i)].spectralFlux), 0.0, 0.5)
                                         : 0.0;
            // Keep unclamped until after local-peak detection so saturated peaks don't flatten!
            rawAttack[static_cast<std::size_t>(i)] =
                rise * (0.75 + std::min(8.0, p.crest) * 0.06) + 0.25 * bandBoost;
        }

        // Path 4: Transition raw score (20ms averaged before vs after, both valid, modest RMS ratio!)
        // Store unclamped positiveFlux (0..1) so local-peak finds the exact transition bin!
        if (i >= 2 && i + 1 < count) {
            std::array<float, 6> before{}, after{};
            double rmsBefore = 0.0, rmsAfter = 0.0;
            if (avgBandDist(i - 2, i - 1, before, rmsBefore) &&
                avgBandDist(i, i + 1, after, rmsAfter)) {
                const double fl = positiveFlux(before, after);
                const double rmsRatio = std::max(rmsBefore, rmsAfter) /
                                        std::max(1e-12, std::min(rmsBefore, rmsAfter));
                if (fl >= fluxMin && rmsRatio <= 2.8) {
                    rawTrans[static_cast<std::size_t>(i)] = fl;
                }
            }
        }
    }

    // Pass B: local maxima for Attack & Transition + Sustain, Friction, Tail evaluation
    for (int i = 0; i < count; ++i) {
        if (cancel && (i & 1023) == 0) cancel->throwIfCancelled();
        const auto& p = base->probes[static_cast<std::size_t>(i)];
        const auto& cb = base->coarse[static_cast<std::size_t>(i)];
        const double rf = regionFloor[static_cast<std::size_t>(regionOf(i))];
        if (p.rms < rf || !cb.validSignal) continue;

        // 0: Attack (single local maximum in rising run!)
        if (rawAttack[static_cast<std::size_t>(i)] > 0.0) {
            const double cur = rawAttack[static_cast<std::size_t>(i)];
            const bool isLocal = (i == 0 || rawAttack[static_cast<std::size_t>(i - 1)] <= cur) &&
                                 (i + 1 >= count || rawAttack[static_cast<std::size_t>(i + 1)] < cur);
            if (isLocal) {
                addPathHit(i, 0, std::clamp(cur, 0.0, 1.0));
                ++idx.pathPassCounts[0];
            }
        }

        // 1: Sustain (50ms+ steady RMS & band stability; avoids EOF-truncated stubs when file >= 80ms!)
        {
            const int winBins = std::min(8, count - i);
            const bool lenOk = (count >= 12) ? (winBins >= 8)
                             : (count >= 8)  ? (winBins >= 5)
                                             : (winBins >= 1);
            if (lenOk) {
                double maxRelDiff = 0.0;
                double maxFl = 0.0;
                bool allValid = true;
                for (int j = i + 1; j < i + winBins; ++j) {
                    const auto& pj = base->probes[static_cast<std::size_t>(j)];
                    const auto& cj = base->coarse[static_cast<std::size_t>(j)];
                    if (pj.rms < rf || !cj.validSignal) { allValid = false; break; }
                    maxRelDiff = std::max(maxRelDiff, std::abs(pj.rms - p.rms) / std::max(p.rms, 1e-12));
                    maxFl = std::max(maxFl, static_cast<double>(cj.spectralFlux));
                }
                const double rise = p.novelty / p.rms;
                const double susTol = 0.35 + 0.15 * s;
                if (allValid && (rise <= 0.20 || i == 0) && maxRelDiff <= susTol && maxFl <= 0.28) {
                    const double stab = 1.0 - std::clamp(maxRelDiff / susTol, 0.0, 1.0);
                    const double flStab = 1.0 - std::clamp(maxFl / 0.28, 0.0, 1.0);
                    const double levelFactor = std::clamp(p.rms / std::max(base->globalMaxRms, 1e-12), 0.15, 1.0);
                    const double score = std::clamp(0.50 * stab + 0.30 * flStab + 0.20 * levelFactor, 0.05, 1.0);
                    addPathHit(i, 1, score);
                    ++idx.pathPassCounts[1];
                }
            }
        }

        // 2: Friction (high mid-high ratio + spread across multiple upper bands + short variation)
        {
            const double hiShare = static_cast<double>(cb.bandShare[3]) +
                                   static_cast<double>(cb.bandShare[4]) +
                                   static_cast<double>(cb.bandShare[5]);
            const double hiThresh = 0.48 - 0.18 * s;
            if (hiShare >= hiThresh) {
                // Upper-band spread (entropy proxy: penalizes single concentrated band)
                double maxUpper = std::max({cb.bandShare[3], cb.bandShare[4], cb.bandShare[5]});
                const double spread = (hiShare > 1e-6) ? std::clamp(1.0 - (maxUpper / hiShare - 0.333) / 0.667, 0.0, 1.0) : 0.0;
                const double var = std::clamp(static_cast<double>(cb.bandVariation) * 2.5, 0.0, 1.0);
                if (spread >= 0.15 || cb.bandShare[4] + cb.bandShare[5] >= 0.45) {
                    const double score = std::clamp(0.50 * hiShare + 0.35 * spread + 0.15 * var, 0.05, 1.0);
                    addPathHit(i, 2, score);
                    ++idx.pathPassCounts[2];
                }
            }
        }

        // 3: Tail (preceded by higher valid peak 20..120ms earlier, decaying smoothly over 30..100ms,
        //    never crossing next attack and never counting abrupt silence cutoff!)
        if (i >= 2 && i + 3 < count) {
            double prevPeak = 0.0;
            for (int j = std::max(0, i - 12); j <= i - 2; ++j) {
                prevPeak = std::max(prevPeak, base->probes[static_cast<std::size_t>(j)].rms);
            }
            if (prevPeak >= p.rms * 1.18) {
                int decaySteps = 0;
                int checkedSteps = 0;
                bool hitAttackOrCutoff = false;
                double prevE = p.rms;
                const int maxLook = std::min(count - 1, i + 8);
                for (int j = i + 1; j <= maxLook; ++j) {
                    if (rawAttack[static_cast<std::size_t>(j)] > 0.0) {
                        if (checkedSteps < 3) hitAttackOrCutoff = true;
                        break;
                    }
                    const double curE = base->probes[static_cast<std::size_t>(j)].rms;
                    if (curE < globalFloor * 0.25 && checkedSteps < 3) {
                        hitAttackOrCutoff = true; // abrupt silence cutoff is NOT a decaying tail!
                        break;
                    }
                    if (curE <= prevE * 1.02) ++decaySteps;
                    ++checkedSteps;
                    prevE = curE;
                }
                const double endE = base->probes[static_cast<std::size_t>(std::min(count - 1, i + checkedSteps))].rms;
                if (!hitAttackOrCutoff && checkedSteps >= 3 && decaySteps >= checkedSteps - 1 &&
                    endE < p.rms * 0.90) {
                    const double dropRatio = std::clamp((p.rms - endE) / std::max(p.rms, 1e-12), 0.0, 1.0);
                    const double monoRatio = static_cast<double>(decaySteps) / static_cast<double>(checkedSteps);
                    const double score = std::clamp(0.55 * dropRatio + 0.45 * monoRatio, 0.05, 1.0);
                    addPathHit(i, 3, score);
                    ++idx.pathPassCounts[3];
                }
            }
        }

        // 4: Transition (local peak within +-2 bins = +-20ms)
        if (rawTrans[static_cast<std::size_t>(i)] > 0.0) {
            const double cur = rawTrans[static_cast<std::size_t>(i)];
            bool isPeak = true;
            for (int j = std::max(0, i - 2); j <= std::min(count - 1, i + 2); ++j) {
                if (j == i) continue;
                const double other = rawTrans[static_cast<std::size_t>(j)];
                if (other > cur || (other == cur && j < i)) {
                    isPeak = false;
                    break;
                }
            }
            if (isPeak) {
                const double normScore = std::clamp(cur / std::max(0.25, fluxMin * 1.6), 0.0, 1.0);
                addPathHit(i, 4, normScore);
                ++idx.pathPassCounts[4];
            }
        }
    }

    // SOUND-P5.5 B2: Quiet-region coarse path (multi-v2 only, up to 1/4 coarse budget).
    // Allows quiet friction, transitions, and tails >= +6 dB above ~1s 20th-percentile local floor
    // and RMS > 1e-5, excluding silence, flat noise floor, and file-edge clicks.
    std::vector<CoarseCand> quietCands;
    if (isMultiV2) {
        const double hiThresh = 0.48 - 0.18 * s;
        for (int i = 2; i + 2 < count; ++i) {
            const auto& cb = base->coarse[static_cast<std::size_t>(i)];
            if (cb.validSignal || !cb.quietSignal) continue;
            const auto& p = base->probes[static_cast<std::size_t>(i)];
            if (p.rms <= 1e-5) continue;

            CoarseCand qc;
            qc.binIndex = i;
            qc.region = regionOf(i);
            qc.isQuietPath = true;

            // Friction in quiet region
            const double hiShare = static_cast<double>(cb.bandShare[3]) +
                                   static_cast<double>(cb.bandShare[4]) +
                                   static_cast<double>(cb.bandShare[5]);
            if (hiShare >= hiThresh) {
                const double maxUpper = std::max({cb.bandShare[3], cb.bandShare[4], cb.bandShare[5]});
                const double spread = (hiShare > 1e-6)
                                          ? std::clamp(1.0 - (maxUpper / hiShare - 0.333) / 0.667, 0.0, 1.0)
                                          : 0.0;
                const double var = std::clamp(static_cast<double>(cb.bandVariation) * 2.5, 0.0, 1.0);
                if (spread >= 0.15 || cb.bandShare[4] + cb.bandShare[5] >= 0.45) {
                    qc.evidenceMask |= static_cast<std::uint8_t>(1u << 2);
                    qc.evidence[2] = static_cast<float>(std::clamp(0.50 * hiShare + 0.35 * spread + 0.15 * var, 0.05, 1.0));
                }
            }
            // Transition in quiet region (20ms band flux)
            if (cb.spectralFlux >= static_cast<float>(fluxMin)) {
                qc.evidenceMask |= static_cast<std::uint8_t>(1u << 4);
                qc.evidence[4] = static_cast<float>(std::clamp(static_cast<double>(cb.spectralFlux) / std::max(0.25, fluxMin * 1.6), 0.05, 1.0));
            }
            // Tail in quiet region (preceded by higher peak 20..120ms earlier, decaying smoothly)
            if (i >= 2 && i + 3 < count) {
                double prevPk = 0.0;
                for (int j = std::max(0, i - 12); j <= i - 2; ++j) {
                    prevPk = std::max(prevPk, base->probes[static_cast<std::size_t>(j)].rms);
                }
                if (prevPk >= p.rms * 1.25) {
                    int dec = 0, chk = 0;
                    double prevE = p.rms;
                    for (int j = i + 1; j <= std::min(count - 1, i + 6); ++j) {
                        const double curE = base->probes[static_cast<std::size_t>(j)].rms;
                        if (curE <= prevE * 1.02) ++dec;
                        ++chk;
                        prevE = curE;
                    }
                    const double endE = base->probes[static_cast<std::size_t>(std::min(count - 1, i + chk))].rms;
                    if (chk >= 3 && dec >= chk - 1 && endE < p.rms * 0.88) {
                        qc.evidenceMask |= static_cast<std::uint8_t>(1u << 3);
                        qc.evidence[3] = static_cast<float>(std::clamp((p.rms - endE) / std::max(p.rms, 1e-12), 0.05, 1.0));
                    }
                }
            }
            if (qc.evidenceMask != 0) {
                double best = 0.0;
                int bestP = 2;
                for (int k = 0; k < 5; ++k) {
                    if (qc.evidence[static_cast<std::size_t>(k)] > best) {
                        best = qc.evidence[static_cast<std::size_t>(k)];
                        bestP = k;
                    }
                }
                qc.quality = best * 0.90;
                qc.primaryPath = bestP;
                quietCands.push_back(qc);
            }
        }
    }

    // Finalize quality & primaryPath per merged coarse candidate
    for (auto& cc : mergedBins) {
        double best = 0.0;
        int bestPath = 0;
        for (int k = 0; k < 5; ++k) {
            if (cc.evidence[static_cast<std::size_t>(k)] > best) {
                best = cc.evidence[static_cast<std::size_t>(k)];
                bestPath = k;
            }
        }
        cc.quality = best;
        cc.primaryPath = bestPath;
    }

    // Stage 1a: Per-region up to 8 coarse candidates (guaranteeing each triggered path's best first!).
    std::vector<CoarseCand> coarsePool;
    coarsePool.reserve(static_cast<std::size_t>(coarseBudget));
    for (int r = 0; r < effRegions; ++r) {
        std::vector<CoarseCand> regCands;
        for (const auto& cc : mergedBins) {
            if (cc.region == r) regCands.push_back(cc);
        }
        if (regCands.empty()) continue;

        std::vector<CoarseCand> picked;
        auto overlapsPicked = [&](int binIdx) {
            const core::Frame st = base->probes[static_cast<std::size_t>(binIdx)].start;
            for (const auto& pk : picked) {
                if (std::llabs(st - base->probes[static_cast<std::size_t>(pk.binIndex)].start) < minOverlapFrames) {
                    return true;
                }
            }
            return false;
        };

        // 1st pass: pick best for each of the 5 paths if triggered in this region.
        // Prioritize point-in-time events (Attack=0, Transition=4) before broad-span paths (Tail=3, Friction=2, Sustain=1)
        // so steady regions never steal a Transition/Attack boundary via 50ms overlap exclusion.
        for (int pIdx : {0, 4, 3, 2, 1}) {
            int bestIdx = -1;
            double bestVal = 0.0;
            for (int j = 0; j < static_cast<int>(regCands.size()); ++j) {
                const auto& rc = regCands[static_cast<std::size_t>(j)];
                if (!(rc.evidenceMask & (1u << pIdx))) continue;
                if (overlapsPicked(rc.binIndex)) continue;
                const double val = rc.evidence[static_cast<std::size_t>(pIdx)];
                if (val > bestVal ||
                    (val == bestVal && bestIdx >= 0 &&
                     rc.binIndex < regCands[static_cast<std::size_t>(bestIdx)].binIndex)) {
                    bestVal = val;
                    bestIdx = j;
                }
            }
            if (bestIdx >= 0) {
                picked.push_back(regCands[static_cast<std::size_t>(bestIdx)]);
            }
        }

        // 2nd pass: fill remaining region slots up to 8 with O(N) greedy coarse timbre diversity
        // so repeated identical hits within a 5s..50s region never crowd out distinct frequency bands!
        std::vector<double> minDistToPicked(regCands.size(), 1.0);
        auto updateMinDist = [&](const CoarseCand& added) {
            for (std::size_t j = 0; j < regCands.size(); ++j) {
                minDistToPicked[j] = std::min(minDistToPicked[j], coarseDistance(*base, regCands[j], added));
            }
        };
        for (const auto& pk : picked) updateMinDist(pk);

        while (static_cast<int>(picked.size()) < 8) {
            bool anyDistinct = picked.empty();
            if (!picked.empty()) {
                for (std::size_t j = 0; j < regCands.size(); ++j) {
                    if (!overlapsPicked(regCands[j].binIndex) && minDistToPicked[j] > 0.06) {
                        anyDistinct = true;
                        break;
                    }
                }
            }
            int bestIdx = -1;
            double bestScore = -1.0;
            for (std::size_t j = 0; j < regCands.size(); ++j) {
                const auto& rc = regCands[j];
                if (overlapsPicked(rc.binIndex)) continue;
                if (anyDistinct && !picked.empty() && minDistToPicked[j] <= 0.06) continue;
                const double sc = picked.empty() ? rc.quality : (0.55 * rc.quality + 0.45 * minDistToPicked[j]);
                const auto qs = static_cast<std::int64_t>(std::llround(sc * 1e6));
                const auto qb = static_cast<std::int64_t>(std::llround(bestScore * 1e6));
                if (bestIdx < 0 || qs > qb ||
                    (qs == qb && rc.binIndex < regCands[static_cast<std::size_t>(bestIdx)].binIndex)) {
                    bestIdx = static_cast<int>(j);
                    bestScore = sc;
                }
            }
            if (bestIdx < 0) break;
            picked.push_back(regCands[static_cast<std::size_t>(bestIdx)]);
            updateMinDist(picked.back());
        }
        for (auto& pk : picked) coarsePool.push_back(std::move(pk));
    }

    // Cap regular coarsePool, then merge up to 1/4 coarseBudget of quiet-region candidates (P5.5 B2)
    if (isMultiV2 && !quietCands.empty()) {
        std::sort(quietCands.begin(), quietCands.end(), [](const CoarseCand& a, const CoarseCand& b) {
            const auto qa = static_cast<std::int64_t>(std::llround(a.quality * 1e6));
            const auto qb = static_cast<std::int64_t>(std::llround(b.quality * 1e6));
            if (qa != qb) return qa > qb;
            return a.binIndex < b.binIndex;
        });
        const int quietCap = std::max(1, coarseBudget / 4);
        int quietAdded = 0;
        for (const auto& qc : quietCands) {
            if (quietAdded >= quietCap) break;
            const core::Frame st = base->probes[static_cast<std::size_t>(qc.binIndex)].start;
            bool overlaps = false;
            for (const auto& ex : coarsePool) {
                if (std::llabs(st - base->probes[static_cast<std::size_t>(ex.binIndex)].start) < minOverlapFrames) {
                    overlaps = true;
                    break;
                }
            }
            if (overlaps) continue;
            if (static_cast<int>(coarsePool.size()) >= coarseBudget) {
                // Replace lowest-quality regular coarse candidate if quietCap not yet reached
                auto minIt = std::min_element(coarsePool.begin(), coarsePool.end(),
                                              [](const CoarseCand& a, const CoarseCand& b) {
                                                  if (a.isQuietPath != b.isQuietPath) return !a.isQuietPath;
                                                  return a.quality < b.quality;
                                              });
                if (minIt != coarsePool.end() && !minIt->isQuietPath) {
                    *minIt = qc;
                    ++quietAdded;
                } else {
                    break;
                }
            } else {
                coarsePool.push_back(qc);
                ++quietAdded;
            }
        }
        idx.quietCoarseCount = quietAdded;
    }

    if (static_cast<int>(coarsePool.size()) > coarseBudget) {
        std::sort(coarsePool.begin(), coarsePool.end(), [](const CoarseCand& a, const CoarseCand& b) {
            const auto qa = static_cast<std::int64_t>(std::llround(a.quality * 1e6));
            const auto qb = static_cast<std::int64_t>(std::llround(b.quality * 1e6));
            if (qa != qb) return qa > qb;
            return a.binIndex < b.binIndex;
        });
        if (opts.collectDiagnostics) {
            idx.diagnostics.rejectedBudget += static_cast<int>(coarsePool.size()) - coarseBudget;
        }
        coarsePool.resize(static_cast<std::size_t>(coarseBudget));
    }
    idx.coarseCount = static_cast<int>(coarsePool.size());

    // Stage 1b: Greedy diverse selection from coarsePool up to detailBudget (SOUND-P1 §3.3).
    // Utility = 0.55 * quality + 0.25 * minDistance + 0.10 * newKind + 0.10 * newRegion
    // With duplicate-group de-prioritization so repeated identical chunks don't crowd out distinct materials!
    std::vector<CoarseCand> selectedCoarse;
    std::array<bool, 5> seenKind{};
    std::vector<bool> seenRegion(static_cast<std::size_t>(effRegions), false);
    std::vector<bool> usedPool(coarsePool.size(), false);

    while (static_cast<int>(selectedCoarse.size()) < detailBudget) {
        if (cancel) cancel->throwIfCancelled();

        auto overlapsSelected = [&](int binIdx) {
            const core::Frame st = base->probes[static_cast<std::size_t>(binIdx)].start;
            for (const auto& sc : selectedCoarse) {
                if (std::llabs(st - base->probes[static_cast<std::size_t>(sc.binIndex)].start) < minOverlapFrames) {
                    return true;
                }
            }
            return false;
        };

        // Check whether any non-duplicate-group candidate (minDist > 0.06) is available.
        // Always fill ALL distinct candidates up to detailBudget; when only near-duplicates remain,
        // cap backup fill by sensitivity (min 4, full detailBudget at high sensitivity) so repeated
        // clones never monopolize the pool and higher sensitivity is non-shrinking!
        bool anyDistinctAvailable = selectedCoarse.empty();
        if (!selectedCoarse.empty()) {
            for (std::size_t i = 0; i < coarsePool.size(); ++i) {
                if (usedPool[i] || overlapsSelected(coarsePool[i].binIndex)) continue;
                double minD = 1.0;
                for (const auto& sc : selectedCoarse) {
                    minD = std::min(minD, coarseDistance(*base, coarsePool[i], sc));
                }
                if (minD > 0.06) {
                    anyDistinctAvailable = true;
                    break;
                }
            }
        }
        const int dupFillCap = std::min(
            detailBudget,
            std::max(4, static_cast<int>(std::llround(static_cast<double>(detailBudget) * (0.35 + 0.65 * s)))));
        if (!anyDistinctAvailable && static_cast<int>(selectedCoarse.size()) >= dupFillCap) {
            if (opts.collectDiagnostics) ++idx.diagnostics.rejectedBudget;
            break;
        }

        int bestIdx = -1;
        double bestUtil = -1.0;
        for (std::size_t i = 0; i < coarsePool.size(); ++i) {
            if (usedPool[i]) continue;
            if (overlapsSelected(coarsePool[i].binIndex)) {
                usedPool[i] = true;
                if (opts.collectDiagnostics) ++idx.diagnostics.rejectedTimeOverlap;
                continue;
            }
            const auto& cc = coarsePool[i];
            const bool isPointEvent = (cc.primaryPath == 0 || cc.primaryPath == 4);
            double util = 0.0;
            if (selectedCoarse.empty()) {
                util = cc.quality + (isPointEvent ? 0.08 : 0.0);
            } else {
                double minD = 1.0;
                for (const auto& sc : selectedCoarse) {
                    minD = std::min(minD, coarseDistance(*base, cc, sc));
                }
                if (anyDistinctAvailable && minD <= 0.06) {
                    if (opts.collectDiagnostics) ++idx.diagnostics.rejectedNearTimbre;
                    continue; // represent distinct groups first before duplicates!
                }
                const double newKind = seenKind[static_cast<std::size_t>(cc.primaryPath)] ? 0.0 : 1.0;
                const double newReg = (cc.region >= 0 && cc.region < effRegions &&
                                       !seenRegion[static_cast<std::size_t>(cc.region)])
                                          ? 1.0
                                          : 0.0;
                util = 0.55 * cc.quality + 0.25 * minD + 0.10 * newKind + 0.10 * newReg +
                       (isPointEvent ? 0.06 : 0.0);
            }
            const auto qu = static_cast<std::int64_t>(std::llround(util * 1e6));
            const auto qb = static_cast<std::int64_t>(std::llround(bestUtil * 1e6));
            if (bestIdx < 0 || qu > qb ||
                (qu == qb && cc.binIndex < coarsePool[static_cast<std::size_t>(bestIdx)].binIndex)) {
                bestIdx = static_cast<int>(i);
                bestUtil = util;
            }
        }
        if (bestIdx < 0) break;

        usedPool[static_cast<std::size_t>(bestIdx)] = true;
        auto chosen = coarsePool[static_cast<std::size_t>(bestIdx)];
        chosen.utility = bestUtil;
        seenKind[static_cast<std::size_t>(chosen.primaryPath)] = true;
        if (chosen.region >= 0 && chosen.region < effRegions) {
            seenRegion[static_cast<std::size_t>(chosen.region)] = true;
        }
        selectedCoarse.push_back(std::move(chosen));
    }

    // Stage 1c: Restore any protected/locked candidate IDs that fell outside the default ranking
    // (SOUND-P1 §6.2). When all protected IDs are already present, selectedCoarse and its order
    // remain 100% identical to an unprotected scan (guarantees bit-exact session reload in Transfer!).
    if (!opts.protectedCandidateIds.empty()) {
        std::unordered_set<std::string> presentIds;
        for (auto& sc : selectedCoarse) {
            const auto& pr = base->probes[static_cast<std::size_t>(sc.binIndex)];
            const auto cid = makeCandidateId(inf.contentFingerprint, inf.firstSourceFrame,
                                             inf.endSourceFrame, pr.start, sc.attack);
            presentIds.insert(cid);
        }
        std::unordered_set<std::string> missing;
        for (const auto& pid : opts.protectedCandidateIds) {
            if (!pid.empty() && !presentIds.contains(pid)) missing.insert(pid);
        }
        // Mark already-present protected items so we don't evict them when inserting missing ones
        std::unordered_set<std::string> protectedSet(opts.protectedCandidateIds.begin(),
                                                     opts.protectedCandidateIds.end());
        for (auto& sc : selectedCoarse) {
            const auto& pr = base->probes[static_cast<std::size_t>(sc.binIndex)];
            const auto cid = makeCandidateId(inf.contentFingerprint, inf.firstSourceFrame,
                                             inf.endSourceFrame, pr.start, sc.attack);
            if (protectedSet.contains(cid)) {
                sc.isProtected = true;
                sc.protectedId = cid;
            }
        }
        for (int i = 0; i < count && !missing.empty(); ++i) {
            const auto& pr = base->probes[static_cast<std::size_t>(i)];
            for (bool atk : {true, false}) {
                const auto cid = makeCandidateId(inf.contentFingerprint, inf.firstSourceFrame,
                                                 inf.endSourceFrame, pr.start, atk);
                if (!missing.contains(cid)) continue;
                CoarseCand pc;
                pc.binIndex = i;
                pc.region = regionOf(i);
                pc.attack = atk;
                pc.isProtected = true;
                pc.protectedId = cid;
                pc.quality = 0.5;
                pc.utility = 0.5;
                if (auto it = binToCand.find(i); it != binToCand.end()) {
                    pc.evidence = mergedBins[it->second].evidence;
                    pc.evidenceMask = mergedBins[it->second].evidenceMask;
                    pc.primaryPath = mergedBins[it->second].primaryPath;
                    pc.quality = mergedBins[it->second].quality;
                    pc.utility = pc.quality;
                }
                if (static_cast<int>(selectedCoarse.size()) >= detailBudget) {
                    // SOUND-P5.5 B1: in multi-v2, expand detailBudget up to maxDetailBudget before evicting!
                    if (isMultiV2 && detailBudget < maxDetailBudget) {
                        ++detailBudget;
                        selectedCoarse.push_back(std::move(pc));
                    } else {
                        // Evict lowest-utility non-protected candidate to stay within detailBudget!
                        int evictIdx = -1;
                        double minU = std::numeric_limits<double>::infinity();
                        for (int k = static_cast<int>(selectedCoarse.size()) - 1; k >= 0; --k) {
                            if (selectedCoarse[static_cast<std::size_t>(k)].isProtected) continue;
                            if (selectedCoarse[static_cast<std::size_t>(k)].utility < minU) {
                                minU = selectedCoarse[static_cast<std::size_t>(k)].utility;
                                evictIdx = k;
                            }
                        }
                        if (evictIdx >= 0) {
                            selectedCoarse[static_cast<std::size_t>(evictIdx)] = std::move(pc);
                        }
                    }
                } else {
                    selectedCoarse.push_back(std::move(pc));
                }
                missing.erase(cid);
            }
        }
    }

    const auto tMeasure0 = Clock::now();
    // Stage 2: Multi-resolution per-candidate feature measurement (max 24, cached via featureProvider!).
    std::vector<CandidateEntry> entries;
    entries.reserve(selectedCoarse.size());
    std::unordered_set<std::string> emittedIds;

    auto measureCoarseEntry = [&](const CoarseCand& sc) -> bool {
        if (cancel) cancel->throwIfCancelled();
        const auto& probe = base->probes[static_cast<std::size_t>(sc.binIndex)];
        const std::string cid = makeCandidateId(inf.contentFingerprint, inf.firstSourceFrame,
                                                inf.endSourceFrame, probe.start, sc.attack);
        if (emittedIds.contains(cid)) return false;
        emittedIds.insert(cid);

        MeasuredCandidate mc = featureProvider
                                   ? featureProvider(probe, cid, sc.attack, sc.evidence, sc.evidenceMask)
                                   : measureSourceCandidate(reader, *base, probe, sc.attack,
                                                            sc.evidence, sc.evidenceMask);

        CandidateEntry e;
        e.id = cid;
        e.attack = sc.attack;
        e.binIndex = sc.binIndex;
        e.binStartFrame = probe.start;
        e.impactFrame = mc.impactFrame;
        e.sourceFrame = inf.decodedOrigin + inf.firstSourceFrame +
                        core::mapSourceToInternalFrame(mc.impactFrame, 0, inf.engineHz, inf.sourceHz);
        e.score = sc.quality;
        e.selectionUtility = sc.utility;
        e.timbre = std::move(mc.timbre);
        e.sourceFeatures = std::move(mc.sourceFeatures);
        e.componentKind = ComponentKind::Raw;
        e.isQuietPath = sc.isQuietPath;
        entries.push_back(std::move(e));
        return true;
    };

    for (const auto& sc : selectedCoarse) {
        measureCoarseEntry(sc);
    }

    // SOUND-P5.5 B1: Adaptive detail expansion (2R -> 4R, max 48) in multi-v2 when role-distinct
    // valid Bodies fall below (Kick 3, Snare 4, Hat 4, Texture 4) or near-duplicates >= 1/3!
    if (isMultiV2 && static_cast<int>(entries.size()) < maxDetailBudget) {
        static constexpr std::array<int, 4> kRoleTarget{3, 4, 4, 4};

        auto analyzeRoleBodies = [&](std::array<int, 4>& distinctOut, int& nearDupOut) {
            distinctOut.fill(0);
            nearDupOut = 0;
            for (std::size_t i = 0; i < entries.size(); ++i) {
                if (entries[i].componentKind != ComponentKind::Raw) continue;
                double minD = std::numeric_limits<double>::infinity();
                for (std::size_t j = 0; j < entries.size(); ++j) {
                    if (i == j || entries[j].componentKind != ComponentKind::Raw) continue;
                    minD = std::min(minD, sourceFeatureDistance(entries[i].sourceFeatures,
                                                                entries[j].sourceFeatures));
                }
                if (std::isfinite(minD) && minD <= 0.08) ++nearDupOut;
            }
            for (int r = 0; r < 4; ++r) {
                std::vector<const CandidateEntry*> reps;
                for (const auto& e : entries) {
                    if (e.componentKind != ComponentKind::Raw || !e.sourceFeatures.hasDetailedFeatures) continue;
                    if (e.sourceFeatures.affinity[static_cast<std::size_t>(r)] < 0.28f) continue;
                    bool dup = false;
                    for (const auto* prev : reps) {
                        if (sourceFeatureDistance(e.sourceFeatures, prev->sourceFeatures) <= 0.08) {
                            dup = true;
                            break;
                        }
                    }
                    if (!dup) reps.push_back(&e);
                }
                distinctOut[static_cast<std::size_t>(r)] = static_cast<int>(reps.size());
            }
        };

        auto coarseRoleFit = [&](const CoarseCand& cc, int r) -> double {
            const auto& cb = base->coarse[static_cast<std::size_t>(cc.binIndex)];
            if (r == 0) return static_cast<double>(cb.bandShare[0]) * 0.65 + static_cast<double>(cc.evidence[0]) * 0.35;
            if (r == 1) {
                const double mid = static_cast<double>(cb.bandShare[1] + cb.bandShare[2] + cb.bandShare[3]);
                return mid * 0.50 + static_cast<double>(cc.evidence[0]) * 0.25 + static_cast<double>(cc.evidence[2]) * 0.25;
            }
            if (r == 2) {
                const double hi = static_cast<double>(cb.bandShare[4] + cb.bandShare[5]);
                return hi * 0.55 + static_cast<double>(cc.evidence[2]) * 0.45;
            }
            return 0.35 * static_cast<double>(cc.evidence[4]) + 0.35 * static_cast<double>(cc.evidence[3]) +
                   0.30 * static_cast<double>(cc.evidence[2]);
        };

        while (static_cast<int>(entries.size()) < maxDetailBudget) {
            if (cancel) cancel->throwIfCancelled();
            std::array<int, 4> distBefore{};
            int ndBefore = 0;
            analyzeRoleBodies(distBefore, ndBefore);

            bool anyDeficit = false;
            for (int r = 0; r < 4; ++r) {
                if (distBefore[static_cast<std::size_t>(r)] < kRoleTarget[static_cast<std::size_t>(r)]) {
                    anyDeficit = true;
                    break;
                }
            }
            const bool highNearDup = (!entries.empty() && ndBefore * 3 >= static_cast<int>(entries.size()));
            if (!anyDeficit && !highNearDup) break;

            const int stepLimit = std::min(effRegions, maxDetailBudget - static_cast<int>(entries.size()));
            int addedThisRound = 0;
            for (int step = 0; step < stepLimit; ++step) {
                int bestIdx = -1;
                double bestScore = -1.0;
                for (std::size_t i = 0; i < coarsePool.size(); ++i) {
                    if (usedPool[i]) continue;
                    const auto& cc = coarsePool[i];
                    const core::Frame st = base->probes[static_cast<std::size_t>(cc.binIndex)].start;
                    bool ov = false;
                    for (const auto& e : entries) {
                        if (std::llabs(st - e.binStartFrame) < minOverlapFrames) { ov = true; break; }
                    }
                    if (ov) {
                        usedPool[i] = true;
                        continue;
                    }
                    double roleBonus = 0.0;
                    for (int r = 0; r < 4; ++r) {
                        if (distBefore[static_cast<std::size_t>(r)] < kRoleTarget[static_cast<std::size_t>(r)]) {
                            roleBonus = std::max(roleBonus, coarseRoleFit(cc, r));
                        }
                    }
                    const double regBonus =
                        (cc.region >= 0 && cc.region < effRegions &&
                         !seenRegion[static_cast<std::size_t>(cc.region)])
                            ? 0.20
                            : 0.0;
                    const double sc = 0.45 * cc.quality + 0.35 * roleBonus + regBonus;
                    const auto qs = static_cast<std::int64_t>(std::llround(sc * 1e6));
                    const auto qb = static_cast<std::int64_t>(std::llround(bestScore * 1e6));
                    if (bestIdx < 0 || qs > qb ||
                        (qs == qb && cc.binIndex < coarsePool[static_cast<std::size_t>(bestIdx)].binIndex)) {
                        bestIdx = static_cast<int>(i);
                        bestScore = sc;
                    }
                }
                if (bestIdx < 0) break;
                usedPool[static_cast<std::size_t>(bestIdx)] = true;
                auto chosen = coarsePool[static_cast<std::size_t>(bestIdx)];
                chosen.utility = bestScore;
                if (chosen.region >= 0 && chosen.region < effRegions) {
                    seenRegion[static_cast<std::size_t>(chosen.region)] = true;
                }
                if (measureCoarseEntry(chosen)) ++addedThisRound;
            }
            if (addedThisRound == 0) break;

            std::array<int, 4> distAfter{};
            int ndAfter = 0;
            analyzeRoleBodies(distAfter, ndAfter);
            bool gained = false;
            for (int r = 0; r < 4; ++r) {
                if (distBefore[static_cast<std::size_t>(r)] < kRoleTarget[static_cast<std::size_t>(r)] &&
                    distAfter[static_cast<std::size_t>(r)] > distBefore[static_cast<std::size_t>(r)]) {
                    gained = true;
                    break;
                }
            }
            const int distinctTotalBefore = static_cast<int>(entries.size()) - addedThisRound - ndBefore;
            const int distinctTotalAfter = static_cast<int>(entries.size()) - ndAfter;
            if (!gained && distinctTotalAfter <= distinctTotalBefore) break;
        }
    }

    // SOUND-P5.5 B2: Overlapping residual component inspection (multi-v2 only, max 8 detail windows).
    // Extracts short friction/transient residuals buried under strong sustained harmonics.
    int residualCount = 0;
    if (isMultiV2 && !entries.empty()) {
        std::vector<std::size_t> inspectOrder;
        inspectOrder.reserve(entries.size());
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].componentKind != ComponentKind::Raw) continue;
            if (entries[i].sourceFeatures.observedMs < 25.0f) continue;
            inspectOrder.push_back(i);
        }
        auto residualPriority = [&](std::size_t i) -> double {
            const auto& sf = entries[i].sourceFeatures;
            const double sus = std::max(static_cast<double>(sf.evidence[1]),
                                        sf.periodicityValid ? static_cast<double>(sf.periodicity) : 0.0);
            const double upper = static_cast<double>(sf.bandShare[3] + sf.bandShare[4] + sf.bandShare[5]);
            const double fricHint = std::max(static_cast<double>(sf.evidence[2]),
                                             static_cast<double>(sf.evidence[4]));
            // Prioritize windows where sustained tone & upper-band / friction / transition coexist
            return 0.50 * sus + 0.30 * std::min(1.0, upper * 3.0) + 0.20 * fricHint;
        };
        std::sort(inspectOrder.begin(), inspectOrder.end(), [&](std::size_t a, std::size_t b) {
            const auto pa = static_cast<std::int64_t>(std::llround(residualPriority(a) * 1e6));
            const auto pb = static_cast<std::int64_t>(std::llround(residualPriority(b) * 1e6));
            if (pa != pb) return pa > pb;
            return entries[a].id < entries[b].id;
        });

        const std::size_t maxInspect = std::min<std::size_t>(8, inspectOrder.size());
        std::vector<CandidateEntry> residualEntries;
        for (std::size_t k = 0; k < maxInspect; ++k) {
            if (cancel) cancel->throwIfCancelled();
            const auto& parent = entries[inspectOrder[k]];
            const auto& probe = base->probes[static_cast<std::size_t>(parent.binIndex)];
            const auto win = gatherWindow(reader, probe, parent.attack);
            const int pcmLen = static_cast<int>(win.pcm[0].size());
            const int validEnd = std::max(0, pcmLen - win.zeroPadTailFrames);
            const int obsFrames = std::max(1, static_cast<int>(std::llround(
                                                  parent.sourceFeatures.observedMs * inf.engineHz / 1000.0)));
            const int obsEnd = std::clamp(win.hit + obsFrames, win.hit, validEnd);

            auto res = extractResidualWindow(win.pcm, inf.engineHz, win.hit, obsEnd);
            if (!res.valid) continue;

            CandidateWindow resWin = win;
            resWin.pcm = std::move(res.pcm);
            std::array<float, 5> resEv = parent.sourceFeatures.evidence;
            resEv[1] = 0.0f; // sustained harmonic suppressed
            resEv[2] = std::max(resEv[2], static_cast<float>(std::clamp(res.highRatioAfter, 0.25, 1.0)));
            const auto resMc = measureWindowPcm(resWin, inf.engineHz, *base, resEv,
                                                static_cast<std::uint8_t>(1u << 2));
            if (sourceFeatureDistance(resMc.sourceFeatures, parent.sourceFeatures) <= 0.08) {
                continue; // must actually differ from original!
            }
            const core::Frame obsEndAbs = parent.impactFrame + std::max<core::Frame>(1, obsEnd - win.hit);
            const std::string rid = makeResidualCandidateId(parent.id, parent.impactFrame, obsEndAbs, kResidualVersion);
            if (emittedIds.contains(rid)) continue;
            emittedIds.insert(rid);

            CandidateEntry re;
            re.id = rid;
            re.attack = false;
            re.binIndex = parent.binIndex;
            re.binStartFrame = parent.binStartFrame;
            re.impactFrame = parent.impactFrame;
            re.sourceFrame = parent.sourceFrame;
            re.score = std::clamp(res.highRatioAfter * 0.6 + std::min(1.0, res.temporalContrast / 4.0) * 0.4,
                                  0.1, 1.0);
            re.selectionUtility = re.score * 0.90;
            re.timbre = std::move(resMc.timbre);
            re.sourceFeatures = std::move(resMc.sourceFeatures);
            re.componentKind = ComponentKind::Residual;
            re.parentCandidateId = parent.id;
            re.processingVersion = std::string(kResidualVersion);
            re.isQuietPath = parent.isQuietPath;
            residualEntries.push_back(std::move(re));
            ++residualCount;
        }
        for (auto& re : residualEntries) entries.push_back(std::move(re));
    }
    const auto tMeasure1 = Clock::now();

    // Stage 3: Compute pairwise fine distances & mark near-duplicates (<= 0.08, SOUND-P1 §5.2).
    // Note: residual components are compared separately so they are never counted as duplicate Bodies.
    int nearDups = 0;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        double bestDist = std::numeric_limits<double>::infinity();
        std::string bestId;
        for (std::size_t j = 0; j < entries.size(); ++j) {
            if (i == j) continue;
            if (entries[i].componentKind != entries[j].componentKind) continue;
            const double d = sourceFeatureDistance(entries[i].sourceFeatures, entries[j].sourceFeatures);
            if (d < bestDist || (std::abs(d - bestDist) < 1e-9 && entries[j].id < bestId)) {
                bestDist = d;
                bestId = entries[j].id;
            }
        }
        if (std::isfinite(bestDist)) {
            entries[i].sourceFeatures.nearestId = bestId;
            entries[i].sourceFeatures.nearestDistance = static_cast<float>(bestDist);
            entries[i].sourceFeatures.nearDuplicate = (bestDist <= 0.08);
            if (entries[i].componentKind == ComponentKind::Raw && entries[i].sourceFeatures.nearDuplicate) {
                ++nearDups;
            }
        }
    }

    // Canonical deterministic ordering: selectionUtility descending (quantized), then id ascending.
    std::sort(entries.begin(), entries.end(), [](const CandidateEntry& a, const CandidateEntry& b) {
        const auto ua = static_cast<std::int64_t>(std::llround(a.selectionUtility * 1e6));
        const auto ub = static_cast<std::int64_t>(std::llround(b.selectionUtility * 1e6));
        if (ua != ub) return ua > ub;
        return a.id < b.id;
    });

    idx.detailedCount = static_cast<int>(entries.size());
    idx.residualCount = residualCount;
    idx.nearDuplicateCount = nearDups;
    idx.candidates = std::move(entries);
    idx.candidatePoolFingerprint = computeCandidatePoolFingerprint(idx);
    idx.measureMs = elapsedMs(tMeasure0, tMeasure1);
    idx.selectMs = elapsedMs(tSelect0, tMeasure0);
    idx.shortlistMs = idx.selectMs + idx.measureMs;
    idx.extraMemoryBytes = base->coarse.capacity() * sizeof(CoarseBin) +
                           idx.candidates.capacity() * sizeof(CandidateEntry);
    return idx;
}

std::vector<CandidateEntry> selectCandidates(const io::SourceReader& reader,
                                             std::span<const drum::Probe> probes,
                                             const IndexOptions& opts) {
    if (opts.selection == SelectionVersion::LegacyV0) {
        return selectCandidatesLegacy(reader, probes, opts);
    }
    // When called with raw probes only (e.g. legacy v2_tests), build base scan & run multi-v1.
    auto base = std::make_shared<BaseSourceScan>(scanBaseSource(reader));
    return selectFromBaseScan(reader, std::move(base), opts).candidates;
}

SourceIndex scanSource(const io::SourceReader& reader, const IndexOptions& opts,
                       core::CancelToken* cancel) {
    auto base = std::make_shared<BaseSourceScan>(scanBaseSource(reader, cancel));
    return selectFromBaseScan(reader, std::move(base), opts, cancel);
}

std::vector<FluxComparisonRow> analyzeMultiBandFlux(const io::SourceReader& reader,
                                                    core::CancelToken* cancel) {
    const auto& inf = reader.info();
    const int fs = inf.engineHz;
    const int binLen = fs / 100;
    constexpr int kFft = 512;
    const int bins = kFft / 2 + 1;

    std::vector<FluxComparisonRow> rows;
    drum::Channels win(static_cast<std::size_t>(inf.channels), drum::Signal(kFft, 0.0));
    std::vector<C> buf(kFft);
    std::array<double, 4> prevBand{};
    double prevRms = 0.0;
    int binIdx = 0;

    for (core::Frame start = 0; start < inf.engineFrames; start += binLen, ++binIdx) {
        if (cancel) cancel->throwIfCancelled();
        const core::Frame avail = std::min<core::Frame>(kFft, inf.engineFrames - start);
        for (auto& ch : win) std::fill(ch.begin(), ch.end(), 0.0);
        if (reader.read(start, avail, win, 0) != avail) {
            throw core::EngineError(core::ErrorCode::ReadShort, "Short read in flux analyzer");
        }

        const core::Frame rmsFrames = std::min<core::Frame>(binLen, avail);
        double energySum = 0.0;
        for (core::Frame i = 0; i < rmsFrames; ++i) {
            double frameE = 0.0;
            for (int c = 0; c < inf.channels; ++c) {
                const double s = win[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)];
                frameE += s * s;
            }
            energySum += frameE / static_cast<double>(inf.channels);
        }
        const double rms = std::sqrt(energySum / static_cast<double>(std::max<core::Frame>(1, rmsFrames)));

        std::array<double, 4> bandPower{};
        for (int c = 0; c < inf.channels; ++c) {
            for (int i = 0; i < kFft; ++i) {
                const double w = 0.5 - 0.5 * std::cos(2.0 * pi * i / kFft);
                buf[static_cast<std::size_t>(i)] =
                    win[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] * w;
            }
            fftRadix2(buf);
            for (int k = 1; k < bins; ++k) {
                const double hz =
                    static_cast<double>(k) * static_cast<double>(fs) / static_cast<double>(kFft);
                bandPower[static_cast<std::size_t>(bandIndexForHz(hz))] +=
                    std::norm(buf[static_cast<std::size_t>(k)]);
            }
        }
        double flux = 0.0;
        for (int b = 0; b < 4; ++b) {
            const double mag = std::sqrt(bandPower[static_cast<std::size_t>(b)]);
            const double prevMag = std::sqrt(prevBand[static_cast<std::size_t>(b)]);
            if (mag > prevMag) flux += (mag - prevMag);
            prevBand[static_cast<std::size_t>(b)] = bandPower[static_cast<std::size_t>(b)];
        }

        rows.push_back({binIdx, start, rms, std::max(0.0, rms - prevRms), flux});
        prevRms = rms;
    }
    return rows;
}

TargetEvent limitObservation(const TargetEvent& input, double durationMs) {
    if (input.bandPower.empty())
        return input; // legacy energy-only analysis
    TargetEvent e;
    e.onsetFrame = input.onsetFrame;
    e.strength = input.strength;
    e.envHopMs = input.envHopMs;
    e.observedMs = std::min(durationMs, input.observedMs);
    std::array<double, 4> peaks{};
    std::array<size_t, 4> peakIndex{};
    for (size_t n = 0; n < input.bandPower.size() && n * e.envHopMs < e.observedMs; ++n) {
        auto row = input.bandPower[n];
        e.bandPower.push_back(row);
        for (int b = 0; b < 4; ++b) {
            e.bandEnergy[b] += row[b];
            e.totalEnergy += row[b];
            if (n * e.envHopMs < 20)
                e.attackRatio += row[b];
            if (row[b] > peaks[b]) {
                peaks[b] = row[b];
                peakIndex[b] = n;
            }
        }
    }
    if (e.totalEnergy <= 0)
        return e;
    e.attackRatio /= e.totalEnergy;
    for (double& power : e.bandEnergy)
        power /= e.totalEnergy;
    for (size_t n = 0; n < e.bandPower.size(); ++n) {
        std::array<double, 4> env{};
        for (int b = 0; b < 4; ++b) {
            if (peaks[b] <= 0)
                continue;
            env[b] = std::sqrt(e.bandPower[n][b] / peaks[b]);
            if (n > peakIndex[b] && !e.bandDecayMeasured[b] && env[b] <= 0.1) {
                e.bandDecayMeasured[b] = true;
                e.bandDecayMs[b] = (n - peakIndex[b]) * e.envHopMs;
            }
        }
        e.bandEnvNorm.push_back(env);
    }
    return e;
}

TargetEvent measureEvent(const drum::Channels& pcm, int fs, int onset, int length) {
    TargetEvent raw;
    if (pcm.empty() || fs <= 0 || onset < 0)
        return raw;
    if (pcm.size() > 2 || (pcm.size() == 2 && pcm.front().size() != pcm.back().size()))
        throw core::EngineError(core::ErrorCode::InvalidPcm, "Invalid measurement channels");
    length = std::min({length, static_cast<int>(pcm.front().size()) - onset, fs / 4});
    if (length <= 0)
        return raw;
    const int hop = std::max(1, fs / 200);
    raw.envHopMs = 1000.0 * hop / fs;
    raw.observedMs = 1000.0 * length / fs;
    constexpr int size = 512;
    static const auto hann = [] {
        std::array<double, size> w{};
        for (int i = 0; i < size; ++i)
            w[i] = 0.5 - 0.5 * std::cos(2 * pi * i / size);
        return w;
    }();
    std::vector<C> buf(size);
    for (int center = 0; center < length; center += hop) {
        std::array<double, 4> row{};
        for (auto& ch : pcm) {
            for (int i = 0; i < size; ++i) {
                int t = center + i - size / 2;
                buf[static_cast<std::size_t>(i)] =
                    (t >= 0 && t < length) ? hann[static_cast<std::size_t>(i)] * ch[static_cast<std::size_t>(onset + t)] : 0.0;
            }
            fftRadix2(buf);
            for (int k = 1; k <= size / 2; ++k)
                row[static_cast<std::size_t>(bandIndexForHz(double(k) * fs / size))] +=
                    std::norm(buf[static_cast<std::size_t>(k)]);
        }
        raw.bandPower.push_back(row);
    }
    return limitObservation(raw, raw.observedMs);
}

TargetAnalysis analyzeTarget(const io::SourceReader& targetReader, core::CancelToken* cancel) {
    const auto& inf = targetReader.info();
    const int fs = inf.engineHz;
    const int hop = std::max(1, fs / 200);
    const double hopMs = 1000.0 * static_cast<double>(hop) / static_cast<double>(fs);
    constexpr int kFft = 512;
    const int bins = kFft / 2 + 1;

    TargetAnalysis out;
    out.contentFingerprint = inf.contentFingerprint;
    out.engineHz = fs;
    out.channels = inf.channels;
    out.durationFrames = inf.engineFrames;

    drum::Channels win(static_cast<std::size_t>(inf.channels), drum::Signal(kFft, 0.0));
    std::vector<C> buf(kFft);
    double maxRms = 0.0;

    for (core::Frame start = 0; start < inf.engineFrames; start += hop) {
        if (cancel) cancel->throwIfCancelled();
        const core::Frame avail = std::min<core::Frame>(kFft, inf.engineFrames - start);
        for (auto& ch : win) std::fill(ch.begin(), ch.end(), 0.0);
        if (targetReader.read(start, avail, win, 0) != avail) {
            throw core::EngineError(core::ErrorCode::ReadShort, "Short read in analyzeTarget");
        }

        const core::Frame rmsFrames = avail;
        double eSum = 0.0;
        for (core::Frame i = 0; i < rmsFrames; ++i) {
            double fe = 0.0;
            for (int c = 0; c < inf.channels; ++c) {
                const double s = win[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)];
                fe += s * s;
            }
            eSum += fe / static_cast<double>(inf.channels);
        }
        const double rms = std::sqrt(eSum / static_cast<double>(std::max<core::Frame>(1, rmsFrames)));
        maxRms = std::max(maxRms, rms);

        std::array<double, 4> bandE{};
        for (int c = 0; c < inf.channels; ++c) {
            for (int i = 0; i < kFft; ++i) {
                const double w = 0.5 - 0.5 * std::cos(2.0 * pi * i / kFft);
                buf[static_cast<std::size_t>(i)] =
                    win[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] * w;
            }
            fftRadix2(buf);
            for (int k = 1; k < bins; ++k) {
                const double hz =
                    static_cast<double>(k) * static_cast<double>(fs) / static_cast<double>(kFft);
                bandE[static_cast<std::size_t>(bandIndexForHz(hz))] +=
                    std::norm(buf[static_cast<std::size_t>(k)]);
            }
        }
        out.envelope.push_back({start, bandE, rms});
    }

    if (maxRms <= 1e-8) {
        out.silent = true;
        return out;
    }

    const std::size_t numFrames = out.envelope.size();
    std::vector<double> flux(numFrames, 0.0);
    double maxFlux = 0.0;
    for (std::size_t i = 1; i < numFrames; ++i) {
        double f = 0.0;
        for (int b = 0; b < 4; ++b) {
            const double cur = std::sqrt(out.envelope[i].energy[static_cast<std::size_t>(b)]);
            const double prev = std::sqrt(out.envelope[i - 1].energy[static_cast<std::size_t>(b)]);
            if (cur > prev) f += (cur - prev);
        }
        flux[i] = f;
        maxFlux = std::max(maxFlux, f);
    }
    if (numFrames > 0 && out.envelope[0].totalRms >= maxRms * 0.15) {
        flux[0] = maxFlux > 0.0 ? maxFlux * 0.6 : out.envelope[0].totalRms;
    }

    const double fluxThresh = std::max(1e-6, maxFlux * 0.18);
    const core::Frame minGap = static_cast<core::Frame>(fs * 25 / 1000);
    core::Frame lastOnset = -minGap - 1;

    std::vector<std::size_t> peakBins;
    std::vector<core::Frame> peakOnsets;

    for (std::size_t i = 0; i < numFrames; ++i) {
        if (flux[i] < fluxThresh) continue;
        if (out.envelope[i].totalRms < maxRms * 0.03) continue;
        const bool isPeak = (i == 0 || flux[i] >= flux[i - 1]) &&
                            (i + 1 >= numFrames || flux[i] >= flux[i + 1]);
        if (!isPeak) continue;
        const core::Frame approxStart = out.envelope[i].startFrame;
        if (approxStart - lastOnset < minGap) continue;

        const core::Frame avail = std::min<core::Frame>(kFft, inf.engineFrames - approxStart);
        drum::Channels local(static_cast<std::size_t>(inf.channels),
                             drum::Signal(static_cast<std::size_t>(avail), 0.0));
        if (targetReader.read(approxStart, avail, local, 0) != avail)
            throw core::EngineError(core::ErrorCode::ReadShort, "Short TARGET onset read");
        int localHit = 0;
        double bestAmp = -1.0;
        for (core::Frame j = 0; j < avail; ++j) {
            double a = std::abs(local[0][static_cast<std::size_t>(j)]);
            if (inf.channels == 2) a = std::max(a, std::abs(local[1][static_cast<std::size_t>(j)]));
            if (a > bestAmp) {
                bestAmp = a;
                localHit = static_cast<int>(j);
            }
        }
        const double edgeThresh = bestAmp * 0.15;
        const int walkBack = std::min(localHit, fs * 4 / 1000);
        for (int k = 1; k <= walkBack; ++k) {
            const core::Frame idx = static_cast<core::Frame>(localHit - k);
            double a = std::abs(local[0][static_cast<std::size_t>(idx)]);
            if (inf.channels == 2) a = std::max(a, std::abs(local[1][static_cast<std::size_t>(idx)]));
            if (a < edgeThresh) {
                localHit = static_cast<int>(idx + 1);
                break;
            }
        }
        const core::Frame exactOnset = approxStart + localHit;
        if (exactOnset - lastOnset < minGap) continue;
        lastOnset = exactOnset;
        peakBins.push_back(i);
        peakOnsets.push_back(exactOnset);
    }

    for (std::size_t pIdx = 0; pIdx < peakBins.size(); ++pIdx) {
        const std::size_t i = peakBins[pIdx];
        const core::Frame exactOnset = peakOnsets[pIdx];
        const std::size_t obsFrames =
            static_cast<std::size_t>(std::max(1, static_cast<int>(std::llround(250.0 / hopMs))));
        const std::size_t endFrame = std::min(numFrames, i + obsFrames);

        double detectionEnergy = 0;
        for (size_t f = i; f < endFrame; ++f)
            for (double v : out.envelope[f].energy)
                detectionEnergy += v;
        if (detectionEnergy <= 1e-16)
            continue;
        const auto next = pIdx + 1 < peakOnsets.size() ? peakOnsets[pIdx + 1] : inf.engineFrames;
        const int length = static_cast<int>(std::min<core::Frame>(fs / 4, next - exactOnset));
        drum::Channels eventPcm(static_cast<std::size_t>(inf.channels), drum::Signal(static_cast<std::size_t>(length)));
        if (cancel)
            cancel->throwIfCancelled();
        if (targetReader.read(exactOnset, length, eventPcm, 0) != length)
            throw core::EngineError(core::ErrorCode::ReadShort, "Short TARGET event read");
        auto ev = measureEvent(eventPcm, fs, 0, length);
        double evPeakRms = out.envelope[i].totalRms;
        for (std::size_t f = i; f < std::min(endFrame, i + 4); ++f) {
            evPeakRms = std::max(evPeakRms, out.envelope[f].totalRms);
        }

        ev.onsetFrame = exactOnset;
        ev.strength = std::clamp(evPeakRms / maxRms, 0.0, 1.0);
        out.events.push_back(std::move(ev));
    }
    return out;
}

} // namespace d2::analysis
