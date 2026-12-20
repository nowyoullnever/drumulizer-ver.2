#include "shot_shape.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <limits>
#include <numbers>
#include <vector>

namespace d2::rendering {
namespace {

constexpr double pi = std::numbers::pi;
constexpr int kStftSize = 1024;
constexpr int kStftHop = 256;
constexpr int kStftBins = kStftSize / 2 + 1;
constexpr int kErbBands = 32;
using C = std::complex<double>;

void fftRadix2Local(std::vector<C>& a, bool inverse) {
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
        const C step = std::polar(1.0, (inverse ? 2.0 : -2.0) * pi / static_cast<double>(width));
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
    if (inverse) {
        for (auto& v : a) v /= static_cast<double>(n);
    }
}

inline double hzToErb(double f) noexcept {
    return 21.4 * std::log10(1.0 + 0.00437 * std::max(0.0, f));
}

inline double combineShape(double x, double lo, double hi, double shapedLo, double shapedHi,
                           double msFromImpact, double protectMs) noexcept {
    const double u = std::clamp((msFromImpact - protectMs) / 8.0, 0.0, 1.0);
    if (u == 0.0) return x;
    const double w = 0.5 - 0.5 * std::cos(pi * u);
    return x + w * ((shapedLo - lo) + (shapedHi - hi));
}

double activeRms100msLocal(const drum::Channels& chs, int fs, int lead) noexcept {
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

double peakLocal(const drum::Channels& chs) noexcept {
    double p = 0.0;
    for (const auto& ch : chs) {
        for (double v : ch) p = std::max(p, std::abs(v));
    }
    return p;
}

double lowEnergy80ms(const drum::Channels& lo, int fs, int lead) noexcept {
    if (lo.empty() || lo[0].empty() || fs <= 0) return 0.0;
    const int n = static_cast<int>(lo[0].size());
    const int s0 = std::clamp(lead, 0, n);
    const int s1 = std::min(n, s0 + static_cast<int>(std::llround(fs * 0.080)));
    if (s1 <= s0) return 0.0;
    double sq = 0.0;
    for (const auto& ch : lo) {
        for (int i = s0; i < s1; ++i) sq += ch[static_cast<std::size_t>(i)] * ch[static_cast<std::size_t>(i)];
    }
    return sq / static_cast<double>(lo.size() * static_cast<std::size_t>(s1 - s0));
}

// Cached sqrt-Hann window for 1024-pt STFT (SOUND-P3 §4 & §5).
const std::array<double, kStftSize>& sqrtHann1024() noexcept {
    static const auto win = [] {
        std::array<double, kStftSize> w{};
        for (int i = 0; i < kStftSize; ++i) {
            const double h = 0.5 - 0.5 * std::cos(2.0 * pi * static_cast<double>(i) / static_cast<double>(kStftSize));
            w[static_cast<std::size_t>(i)] = std::sqrt(std::max(0.0, h));
        }
        return w;
    }();
    return win;
}

// Per-bin ERB mapping (each active bin inside [180 Hz, min(16kHz, Nyquist)] distributes
// weight w0 + w1 = 1.0 across adjacent bands b0 and b1).
struct ErbMap {
    int fs = 0;
    struct BinWeight {
        bool active = false;
        int b0 = 0;
        int b1 = 0;
        double w0 = 0.0;
        double w1 = 0.0;
    };
    std::array<BinWeight, kStftBins> bins{};
};

ErbMap buildErbMap(int fs) {
    ErbMap m;
    m.fs = fs;
    const double fLo = 180.0;
    const double fHi = std::min(16000.0, 0.495 * static_cast<double>(fs));
    const double eLo = hzToErb(fLo);
    const double eHi = hzToErb(fHi);
    const double eSpan = std::max(1e-6, eHi - eLo);

    for (int k = 1; k < kStftBins; ++k) {
        const double hz = static_cast<double>(k) * static_cast<double>(fs) / static_cast<double>(kStftSize);
        if (hz < fLo || hz > fHi) continue;
        const double pos = std::clamp((hzToErb(hz) - eLo) / eSpan * static_cast<double>(kErbBands - 1),
                                      0.0, static_cast<double>(kErbBands - 1));
        const int b0 = std::min(kErbBands - 1, static_cast<int>(std::floor(pos)));
        const int b1 = std::min(kErbBands - 1, b0 + 1);
        const double frac = (b1 > b0) ? (pos - static_cast<double>(b0)) : 0.0;
        m.bins[static_cast<std::size_t>(k)] = {true, b0, b1, 1.0 - frac, frac};
    }
    return m;
}

const ErbMap& cachedErbMap(int fs) {
    static const ErbMap m44 = buildErbMap(44100);
    static const ErbMap m48 = buildErbMap(48000);
    if (fs == 44100) return m44;
    if (fs == 48000) return m48;
    thread_local ErbMap custom;
    if (custom.fs != fs) custom = buildErbMap(fs);
    return custom;
}

// Find up to 2 observed low-frequency peaks strictly inside 40..180 Hz from the real Body low waveform.
std::vector<double> findLowPeaksHz(const drum::Channels& lo, int fs, int lead, int validObsFrames) {
    std::vector<double> peaks;
    if (lo.empty() || lo[0].empty() || fs <= 0) return peaks;
    const int n = static_cast<int>(lo[0].size());
    const int start = std::clamp(lead, 0, n);
    const int avail = std::min(n - start, (validObsFrames > 0) ? validObsFrames : (n - start));
    // Require sufficient observation (>= 35ms) so we never guess f0 from a tiny click!
    const int minObs = static_cast<int>(std::llround(fs * 0.035));
    if (avail < minObs) return peaks;

    const int useLen = std::min(avail, static_cast<int>(std::llround(fs * 0.160)));
    constexpr int kFft = 4096;
    const int bins = kFft / 2 + 1;
    std::vector<double> power(static_cast<std::size_t>(bins), 0.0);
    std::vector<C> buf(kFft);
    for (const auto& ch : lo) {
        std::fill(buf.begin(), buf.end(), C{0.0, 0.0});
        for (int i = 0; i < useLen && i < kFft; ++i) {
            const double w = 0.5 - 0.5 * std::cos(2.0 * pi * static_cast<double>(i) / static_cast<double>(useLen));
            buf[static_cast<std::size_t>(i)] = ch[static_cast<std::size_t>(start + i)] * w;
        }
        fftRadix2Local(buf, false);
        for (int k = 1; k < bins; ++k) {
            power[static_cast<std::size_t>(k)] += std::norm(buf[static_cast<std::size_t>(k)]);
        }
    }

    const double binHz = static_cast<double>(fs) / static_cast<double>(kFft);
    const int kLo = std::max(2, static_cast<int>(std::ceil(40.0 / binHz)));
    const int kHi = std::min(bins - 2, static_cast<int>(std::floor(180.0 / binHz)));
    double maxPow = 0.0;
    for (int k = kLo; k <= kHi; ++k) maxPow = std::max(maxPow, power[static_cast<std::size_t>(k)]);
    if (maxPow <= 1e-12) return peaks;

    struct Cand { double hz; double pw; };
    std::vector<Cand> cands;
    for (int k = kLo; k <= kHi; ++k) {
        const double p = power[static_cast<std::size_t>(k)];
        if (p < maxPow * 0.18) continue;
        if (p >= power[static_cast<std::size_t>(k - 1)] && p > power[static_cast<std::size_t>(k + 1)]) {
            // Parabolic peak interpolation around k
            const double pL = std::log(power[static_cast<std::size_t>(k - 1)] + 1e-24);
            const double pC = std::log(p + 1e-24);
            const double pR = std::log(power[static_cast<std::size_t>(k + 1)] + 1e-24);
            const double denom = (pL - 2.0 * pC + pR);
            const double delta = (std::abs(denom) > 1e-12) ? std::clamp(0.5 * (pL - pR) / denom, -0.5, 0.5) : 0.0;
            const double hz = std::clamp((static_cast<double>(k) + delta) * binHz, 40.0, 180.0);
            cands.push_back({hz, p});
        }
    }
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.pw > b.pw; });
    for (const auto& c : cands) {
        bool farEnough = true;
        for (double prev : peaks) {
            if (std::abs(c.hz - prev) < 18.0) { farEnough = false; break; }
        }
        if (farEnough) {
            peaks.push_back(c.hz);
            if (peaks.size() >= 2) break;
        }
    }
    return peaks;
}

// Source-driven damped 2nd-order resonator with guaranteed 0 < r < 1 and unity center gain (SOUND-P3 §3.2).
// Fed ONLY by source low waveform; zero state at start, zero impulse/oscillator injection.
drum::Signal runDampedResonator(const drum::Signal& src, int fs, double fcHz, double t20Sec) {
    drum::Signal out(src.size(), 0.0);
    if (src.empty() || fs <= 0 || fcHz <= 10.0) return out;
    const double t20 = std::clamp(t20Sec, 0.03, 0.45);
    const double r = std::clamp(std::exp(-std::log(10.0) / (static_cast<double>(fs) * t20)), 0.01, 0.9992);
    const double w0 = 2.0 * pi * std::clamp(fcHz, 40.0, 180.0) / static_cast<double>(fs);
    const double a1 = 2.0 * r * std::cos(w0);
    const double a2 = r * r;
    // Exact unity peak gain at w0 for H(z) = g * (1 - r*z^-2) / (1 - a1*z^-1 + a2*z^-2)
    const C ejw = std::polar(1.0, w0);
    const C z1 = std::conj(ejw);
    const C z2 = z1 * z1;
    const double numMag = std::abs(1.0 - r * z2);
    const double denMag = std::abs(1.0 - a1 * z1 + a2 * z2);
    const double g = (numMag > 1e-12) ? (denMag / numMag) : (1.0 - r);

    double x1 = 0.0, x2 = 0.0;
    double y1 = 0.0, y2 = 0.0;
    for (std::size_t i = 0; i < src.size(); ++i) {
        const double x0 = src[i];
        const double y0 = g * (x0 - r * x2) + a1 * y1 - a2 * y2;
        out[i] = y0;
        x2 = x1; x1 = x0;
        y2 = y1; y1 = y0;
    }
    return out;
}

// Process low body (< 180 Hz): source-driven damped resonator + Alien one-pass pitch-bend resampling.
drum::Channels shapeLowBody(const drum::Channels& lo, int fs, int lead, int validObsFrames,
                            int protectFrames, const MacroSettings& s, const std::array<double, 5>& wMat,
                            const ShapeInputContext& ctx) {
    drum::Channels shaped = lo;
    const int n = static_cast<int>(lo[0].size());
    const int chs = static_cast<int>(lo.size());
    if (n <= lead + protectFrames + 8) return shaped;

    // Role gating (SOUND-P3 §3.2): Hat skips low shaping; Kick strongest; Texture only when reliable low exists.
    double roleLowScale = 1.0;
    if (ctx.roleIndex == 2) {
        return shaped; // Hat
    } else if (ctx.roleIndex == 1) {
        roleLowScale = 0.45; // Snare
    } else if (ctx.roleIndex == 3) {
        bool hasReliableLow = false;
        if (ctx.bodyFeatures && ctx.bodyFeatures->hasDetailedFeatures) {
            const float lowShare = ctx.bodyFeatures->low40to90 + ctx.bodyFeatures->low90to180;
            hasReliableLow = ctx.bodyFeatures->lowStabilityValid && (lowShare >= 0.12f);
        }
        if (!hasReliableLow) return shaped;
        roleLowScale = 0.55;
    }

    const double lowBefore = lowEnergy80ms(lo, fs, lead);
    if (lowBefore <= 1e-10) return shaped;

    const double wMech = wMat[1];
    const double wAlien = wMat[4];
    const double charDelta = (s.character - 0.5) * 2.0; // -1..+1
    const double idScale = 1.0 - 0.55 * std::clamp(s.identity, 0.0, 1.0);

    // 1. Source-driven damped 2nd-order resonator on up to 2 observed 40..180Hz peaks
    const bool bodyLowStable = (!ctx.bodyFeatures || !ctx.bodyFeatures->hasDetailedFeatures)
                                   ? true
                                   : (ctx.bodyFeatures->lowStabilityValid ||
                                      (ctx.bodyFeatures->low40to90 + ctx.bodyFeatures->low90to180) >= 0.10f);
    const double resAmount =
        roleLowScale * std::clamp(wMech * 0.48 + std::max(0.0, charDelta) * 0.14 * idScale, 0.0, 0.55);
    if (bodyLowStable && resAmount > 1e-4) {
        const auto peaksHz = findLowPeaksHz(lo, fs, lead, validObsFrames);
        if (!peaksHz.empty()) {
            const double t20Sec = 0.075 + 0.14 * std::clamp(s.decay, 0.0, 1.0) + 0.06 * wMech;
            for (int c = 0; c < chs; ++c) {
                drum::Signal resAcc(static_cast<std::size_t>(n), 0.0);
                for (std::size_t p = 0; p < peaksHz.size(); ++p) {
                    const double wt = (peaksHz.size() == 1) ? 1.0 : (p == 0 ? 0.65 : 0.35);
                    auto rSig = runDampedResonator(lo[static_cast<std::size_t>(c)], fs, peaksHz[p], t20Sec);
                    for (int i = 0; i < n; ++i) {
                        resAcc[static_cast<std::size_t>(i)] += wt * rSig[static_cast<std::size_t>(i)];
                    }
                }
                for (int i = 0; i < n; ++i) {
                    shaped[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] +=
                        resAmount * resAcc[static_cast<std::size_t>(i)];
                }
            }
        }
    }

    // 2. Alien one-pass low-end pitch-bend resampling (rate 1.0 -> >= 0.80, NO looping/LFO, skipped if inactive!)
    const double bendDepth = roleLowScale * wAlien * 0.20 * idScale;
    if (bendDepth > 1e-4) {
        const int startBend = std::clamp(lead + protectFrames, 0, n - 1);
        const int validEnd = std::min(n, lead + ((validObsFrames > 0) ? validObsFrames : (n - lead)));
        const int bendSpan = std::max(1, validEnd - startBend);
        const int closeFade = std::max(8, fs * 6 / 1000);

        drum::Channels bent = shaped;
        for (int c = 0; c < chs; ++c) {
            const auto& src = shaped[static_cast<std::size_t>(c)];
            auto& dst = bent[static_cast<std::size_t>(c)];
            double readPos = static_cast<double>(startBend);
            for (int i = startBend; i < n; ++i) {
                const double progress = std::clamp(static_cast<double>(i - startBend) / static_cast<double>(bendSpan),
                                                   0.0, 1.0);
                // Smooth rate slowdown from 1.0 down to max(0.80, 1.0 - bendDepth)
                const double rate = std::max(0.80, 1.0 - bendDepth * progress);
                const int idx0 = static_cast<int>(std::floor(readPos));
                if (idx0 < 0 || idx0 + 1 >= validEnd) {
                    dst[static_cast<std::size_t>(i)] = 0.0;
                } else {
                    const double frac = readPos - static_cast<double>(idx0);
                    double sample = (1.0 - frac) * src[static_cast<std::size_t>(idx0)] +
                                    frac * src[static_cast<std::size_t>(idx0 + 1)];
                    const double distToEnd = static_cast<double>(validEnd - 1) - readPos;
                    if (distToEnd < static_cast<double>(closeFade)) {
                        const double u = std::clamp(distToEnd / static_cast<double>(closeFade), 0.0, 1.0);
                        sample *= 0.5 - 0.5 * std::cos(pi * u);
                    }
                    dst[static_cast<std::size_t>(i)] = sample;
                }
                readPos += rate;
            }
        }
        shaped = std::move(bent);
    }

    // 3. Low-end 3 dB cancellation / instability safety check (SOUND-P3 §3.2)
    const double lowAfter = lowEnergy80ms(shaped, fs, lead);
    if (!std::isfinite(lowAfter) || lowAfter < lowBefore * 0.5012) {
        // Attenuate low delta by half and re-check; if still < -3 dB, revert low to exact original!
        drum::Channels half = lo;
        for (int c = 0; c < chs; ++c) {
            for (int i = 0; i < n; ++i) {
                half[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] =
                    lo[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] +
                    0.45 * (shaped[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] -
                            lo[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)]);
            }
        }
        const double lowHalf = lowEnergy80ms(half, fs, lead);
        shaped = (std::isfinite(lowHalf) && lowHalf >= lowBefore * 0.5012) ? std::move(half) : lo;
    }

    return shaped;
}

// Process mid/high (>= 180 Hz) via 1024-pt STFT + 32-ERB perceptual time-frequency map (SOUND-P3 §4).
drum::Channels shapeHighErbMap(const drum::Channels& hi, int fs, int lead, int validObsFrames,
                               int protectFrames, const MacroSettings& s,
                               const std::array<double, 5>& wMat, core::CancelToken* cancel) {
    const int chs = static_cast<int>(hi.size());
    const int outLen = static_cast<int>(hi[0].size());
    if (outLen <= lead + protectFrames + 8) return hi;

    const auto& win = sqrtHann1024();
    const auto& erbMap = cachedErbMap(fs);

    // Pad both ends by kStftSize so first & last samples sit in full overlap range (SOUND-P3 §4.1).
    const int pad = kStftSize;
    const int paddedLen = outLen + 2 * pad;
    const int numFrames = std::max(1, (paddedLen - kStftSize) / kStftHop + 1);
    const int validSampleLimit = std::min(outLen, lead + ((validObsFrames > 0) ? validObsFrames : (outLen - lead)));

    // 1. Forward STFT per channel (keep only positive half 0..kStftBins-1; Hermitian symmetry restored on IFFT)
    std::vector<std::vector<C>> specL(static_cast<std::size_t>(numFrames), std::vector<C>(kStftBins));
    std::vector<std::vector<C>> specR;
    if (chs == 2) specR.assign(static_cast<std::size_t>(numFrames), std::vector<C>(kStftBins));

    std::vector<C> fftBuf(kStftSize);
    for (int f = 0; f < numFrames; ++f) {
        if (cancel && (f & 15) == 0) cancel->throwIfCancelled();
        const int start = f * kStftHop - pad;
        for (int c = 0; c < chs; ++c) {
            const auto& src = hi[static_cast<std::size_t>(c)];
            for (int i = 0; i < kStftSize; ++i) {
                const int idx = start + i;
                const double v = (idx >= 0 && idx < outLen) ? src[static_cast<std::size_t>(idx)] : 0.0;
                fftBuf[static_cast<std::size_t>(i)] = v * win[static_cast<std::size_t>(i)];
            }
            fftRadix2Local(fftBuf, false);
            auto& dstSpec = (c == 0) ? specL[static_cast<std::size_t>(f)]
                                     : specR[static_cast<std::size_t>(f)];
            for (int k = 0; k < kStftBins; ++k) {
                dstSpec[static_cast<std::size_t>(k)] = fftBuf[static_cast<std::size_t>(k)];
            }
        }
    }

    // 2. Compute 32-ERB energy map E[f, b] = sum w[b,k]*(|L|^2 + |R|^2) without pre-downmixing L+R!
    std::vector<std::array<double, kErbBands>> energy(static_cast<std::size_t>(numFrames));
    std::array<double, kErbBands> bandTotal{};
    std::array<double, kErbBands> bandPeakVal{};
    std::array<int, kErbBands> bandPeakFrame{};
    double globalMaxE = 0.0;

    for (int f = 0; f < numFrames; ++f) {
        auto& row = energy[static_cast<std::size_t>(f)];
        row.fill(0.0);
        for (int k = 1; k < kStftBins; ++k) {
            const auto& bw = erbMap.bins[static_cast<std::size_t>(k)];
            if (!bw.active) continue;
            double p = std::norm(specL[static_cast<std::size_t>(f)][static_cast<std::size_t>(k)]);
            if (chs == 2) p += std::norm(specR[static_cast<std::size_t>(f)][static_cast<std::size_t>(k)]);
            row[static_cast<std::size_t>(bw.b0)] += bw.w0 * p;
            if (bw.w1 > 0.0) row[static_cast<std::size_t>(bw.b1)] += bw.w1 * p;
        }
        for (int b = 0; b < kErbBands; ++b) {
            const double e = row[static_cast<std::size_t>(b)];
            bandTotal[static_cast<std::size_t>(b)] += e;
            globalMaxE = std::max(globalMaxE, e);
            if (e > bandPeakVal[static_cast<std::size_t>(b)]) {
                bandPeakVal[static_cast<std::size_t>(b)] = e;
                bandPeakFrame[static_cast<std::size_t>(b)] = f;
            }
        }
    }

    if (globalMaxE <= 1e-18) return hi;
    const double eFloor = std::max(1e-16, globalMaxE * 1e-6);

    // Light 1-frame time & 1-band frequency smoothing for stable map reading (SOUND-P3 §4.3)
    std::vector<std::array<double, kErbBands>> smooth(static_cast<std::size_t>(numFrames));
    for (int f = 0; f < numFrames; ++f) {
        for (int b = 0; b < kErbBands; ++b) {
            double acc = 0.0, wSum = 0.0;
            for (int df = -1; df <= 1; ++df) {
                const int ff = f + df;
                if (ff < 0 || ff >= numFrames) continue;
                const double wt = (df == 0) ? 0.5 : 0.25;
                for (int db = -1; db <= 1; ++db) {
                    const int bb = b + db;
                    if (bb < 0 || bb >= kErbBands) continue;
                    const double wb = (db == 0) ? 0.6 : 0.2;
                    acc += wt * wb * energy[static_cast<std::size_t>(ff)][static_cast<std::size_t>(bb)];
                    wSum += wt * wb;
                }
            }
            smooth[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)] = (wSum > 0.0) ? (acc / wSum) : 0.0;
        }
    }

    // Identify top 3 mid-range ERB peak bands (bands 0..17, ~180Hz..2.5kHz) for Mechanical sustain!
    std::array<bool, kErbBands> isMidPeak{};
    {
        std::vector<std::pair<double, int>> midOrder;
        for (int b = 0; b < 18; ++b) {
            if (bandTotal[static_cast<std::size_t>(b)] > eFloor * 4.0) {
                midOrder.push_back({bandTotal[static_cast<std::size_t>(b)], b});
            }
        }
        std::sort(midOrder.begin(), midOrder.end(), [](auto a, auto b) { return a.first > b.first; });
        int picked = 0;
        for (const auto& [val, b] : midOrder) {
            if (picked >= 3) break;
            // Prefer separated local peaks
            if ((b > 0 && isMidPeak[static_cast<std::size_t>(b - 1)]) ||
                (b + 1 < kErbBands && isMidPeak[static_cast<std::size_t>(b + 1)])) {
                continue;
            }
            isMidPeak[static_cast<std::size_t>(b)] = true;
            ++picked;
        }
    }

    // 3. Blend Material XY + Character + Identity target parameters ONCE (SOUND-P3 §4)
    const double rXY = std::max(std::abs(s.materialX), std::abs(s.materialY));
    // Smooth radial response near XY center so tiny drags don't jump to full corner effect!
    const double cornerCurve = (rXY > 0.0) ? (0.45 + 0.55 * rXY) : 0.0;
    const double wMech = wMat[1] * cornerCurve;
    const double wDig = wMat[2] * cornerCurve;
    const double wDeg = wMat[3] * cornerCurve;
    const double wAlien = wMat[4] * cornerCurve;
    const double wAuto = std::max(0.0, 1.0 - (wMech + wDig + wDeg + wAlien));

    const double charSigned = std::clamp((s.character - 0.5) * 2.0, -1.0, 1.0); // -1..+1
    const double idScale = 1.0 - 0.65 * std::clamp(s.identity, 0.0, 1.0);

    // Frame index coordinates corresponding to protection end t0 and valid observation end tValidEnd
    const double t0 = static_cast<double>(pad + lead + protectFrames - kStftSize / 2) / static_cast<double>(kStftHop);
    const double tValidEnd = static_cast<double>(pad + validSampleLimit - kStftSize / 2) / static_cast<double>(kStftHop);
    const double activeFrameSpan = std::max(1.0, tValidEnd - t0);

    // Precompute per-band target time-stretch factor
    std::array<double, kErbBands> stretch{};
    for (int b = 0; b < kErbBands; ++b) {
        const double hiFrac = std::clamp((static_cast<double>(b) - 12.0) / 10.0, 0.0, 1.0); // 0=mid, 1=high
        // Auto: Char -1 -> mid 0.80 / high 0.60; Char 0 -> 1.0 / 1.0; Char +1 -> mid 1.35 / high 1.10
        const double autoMid = (charSigned < 0.0) ? (1.0 + 0.20 * charSigned) : (1.0 + 0.35 * charSigned);
        const double autoHigh = (charSigned < 0.0) ? (1.0 + 0.40 * charSigned) : (1.0 + 0.10 * charSigned);
        const double stAuto = (1.0 - hiFrac) * autoMid + hiFrac * autoHigh;

        // Mechanical: firm mid body (1.08), faster high closure (0.75) modulated by Character
        const double mechMid = (isMidPeak[static_cast<std::size_t>(b)] ? 1.18 : 1.02) + 0.15 * charSigned;
        const double mechHigh = 0.75 + 0.15 * charSigned;
        const double stMech = (1.0 - hiFrac) * mechMid + hiFrac * mechHigh;

        // Digital: tighter mid (0.70), stepped high (0.85) modulated by Character
        const double stDig = (1.0 - hiFrac) * (0.70 + 0.18 * charSigned) + hiFrac * (0.85 + 0.15 * charSigned);

        // Degraded: slightly compressed high decay
        const double stDeg = (1.0 - hiFrac) * (0.95 + 0.15 * charSigned) + hiFrac * (0.78 + 0.15 * charSigned);

        // Alien: expansive mid/high sway
        const double stAlien = (1.0 - hiFrac) * (1.12 + 0.20 * charSigned) + hiFrac * (1.05 + 0.15 * charSigned);

        const double blended = wAuto * stAuto + wMech * stMech + wDig * stDig + wDeg * stDeg + wAlien * stAlien;
        stretch[static_cast<std::size_t>(b)] = std::clamp(1.0 + (blended - 1.0) * idScale, 0.48, 1.65);
    }

    // Helper: bilinear read of smooth energy map at (u, v); strictly 0 outside valid range!
    auto sampleSmooth = [&](double u, double v) -> double {
        if (u < 0.0 || u > tValidEnd || v < 0.0 || v > static_cast<double>(kErbBands - 1)) return 0.0;
        const int u0 = std::clamp(static_cast<int>(std::floor(u)), 0, numFrames - 1);
        const int u1 = std::min(numFrames - 1, u0 + 1);
        const double fu = std::clamp(u - static_cast<double>(u0), 0.0, 1.0);
        const int v0 = std::clamp(static_cast<int>(std::floor(v)), 0, kErbBands - 1);
        const int v1 = std::min(kErbBands - 1, v0 + 1);
        const double fv = std::clamp(v - static_cast<double>(v0), 0.0, 1.0);

        const double e00 = (u0 <= tValidEnd) ? smooth[static_cast<std::size_t>(u0)][static_cast<std::size_t>(v0)] : 0.0;
        const double e10 = (u1 <= tValidEnd) ? smooth[static_cast<std::size_t>(u1)][static_cast<std::size_t>(v0)] : 0.0;
        const double e01 = (u0 <= tValidEnd) ? smooth[static_cast<std::size_t>(u0)][static_cast<std::size_t>(v1)] : 0.0;
        const double e11 = (u1 <= tValidEnd) ? smooth[static_cast<std::size_t>(u1)][static_cast<std::size_t>(v1)] : 0.0;
        const double top = (1.0 - fu) * e00 + fu * e10;
        const double bot = (1.0 - fu) * e01 + fu * e11;
        return (1.0 - fv) * top + fv * bot;
    };

    const double minGainLin = std::pow(10.0, -18.0 / 20.0); // -18 dB
    const double maxGainLin = std::pow(10.0, 9.0 / 20.0);   // +9 dB

    // 4. Compute time-varying ERB gains and apply to original complex spectrum (preserving phase & stereo!)
    std::array<double, kErbBands> bandGain{};
    for (int f = 0; f < numFrames; ++f) {
        if (cancel && (f & 15) == 0) cancel->throwIfCancelled();
        const double t = static_cast<double>(f);
        if (t <= t0) {
            continue; // protected attack region stays untouched!
        }

        const double dt = t - t0;
        const double progress = std::clamp(dt / activeFrameSpan, 0.0, 1.0);
        // Alien shift envelope: 0 right after attack -> peaks in mid body -> recedes near end (SOUND-P3 §4)
        const double alienEnv = std::sin(pi * progress);

        for (int b = 0; b < kErbBands; ++b) {
            const double eCurr = smooth[static_cast<std::size_t>(f)][static_cast<std::size_t>(b)];
            if (eCurr <= eFloor) {
                bandGain[static_cast<std::size_t>(b)] = 1.0; // never divide by zero or amplify silence!
                continue;
            }

            const double hiFrac = std::clamp((static_cast<double>(b) - 12.0) / 10.0, 0.0, 1.0);
            double u = t0 + dt / stretch[static_cast<std::size_t>(b)];

            // Digital: group high-band map read time in 2..3 hop steps with short edge blend (SOUND-P3 §4)
            if (wDig > 1e-4 && hiFrac > 0.1) {
                const double step = 2.0 + 1.0 * std::clamp(s.character, 0.0, 1.0); // 2..3 hops
                const double cell = std::floor((u - t0) / step);
                const double fracInCell = ((u - t0) / step) - cell;
                // Smooth 20% transition at step edge so there are no harsh clicks
                double qCell = cell;
                if (fracInCell > 0.80) {
                    const double edgeU = (fracInCell - 0.80) / 0.20;
                    qCell = cell + (0.5 - 0.5 * std::cos(pi * edgeU));
                }
                const double uQuant = t0 + qCell * step;
                const double digMix = wDig * hiFrac * idScale;
                u = (1.0 - digMix) * u + digMix * uQuant;
            }

            // Alien: bend mid peaks and high tail in OPPOSITE ERB directions up to +-3 ERB bands!
            double shift = 0.0;
            if (wAlien > 1e-4) {
                const double dir = (b < 16) ? 1.0 : -1.0;
                const double maxShift = 3.0 * (0.7 + 0.3 * std::abs(charSigned));
                shift = dir * wAlien * maxShift * alienEnv * idScale;
            }
            const double v = static_cast<double>(b) - shift;

            // Read goal energy from inverse (u, v); if shifting into empty target bin, scale down shift cleanly!
            double eGoal = sampleSmooth(u, v);
            if (std::abs(shift) > 0.1 && eGoal <= eFloor) {
                eGoal = sampleSmooth(u, static_cast<double>(b));
            }

            // Differential band decay shaping (relative only — never re-multiplies global P0 decay!):
            double relDecayDb = 0.0;
            // Character left: high closes earlier than mid body -> shifts high-band energy centroid earlier!
            if (charSigned < 0.0) {
                relDecayDb += charSigned * (14.0 * hiFrac + 3.0 * (1.0 - hiFrac)) * progress * idScale;
            } else if (charSigned > 0.0) {
                // Character right: gently delays mid peak / holds existing mid resonance longer!
                const double lateLift = std::sin(pi * std::min(1.0, progress * 1.15));
                relDecayDb += charSigned * (1.0 - hiFrac) * 6.0 * lateLift * idScale;
            }
            // Mechanical: sustain top 2-3 mid peaks longer while closing surrounding/high friction earlier!
            if (wMech > 1e-4) {
                if (isMidPeak[static_cast<std::size_t>(b)]) {
                    relDecayDb += wMech * 5.5 * progress * idScale;
                } else {
                    relDecayDb -= wMech * (3.0 + 7.0 * hiFrac) * progress * idScale;
                }
            }
            // Degraded: progressively suppress weak high-ERB cells + soft 4.5 dB contrast quantization!
            if (wDeg > 1e-4) {
                const double relLevel = eCurr / std::max(eFloor, bandPeakVal[static_cast<std::size_t>(b)]);
                if (hiFrac > 0.2 && relLevel < 0.35) {
                    const double weakAmt = (0.35 - relLevel) / 0.35;
                    relDecayDb -= wDeg * hiFrac * weakAmt * (8.0 + 8.0 * progress) * idScale;
                }
                if (eGoal > eFloor) {
                    const double dbRel = 10.0 * std::log10(eGoal / std::max(eFloor, globalMaxE));
                    const double stepDb = 4.5; // 3..6 dB contrast stepping
                    const double qDb = std::round(dbRel / stepDb) * stepDb;
                    relDecayDb += wDeg * (qDb - dbRel) * 0.5 * idScale;
                }
            }

            eGoal *= std::pow(10.0, relDecayDb / 10.0);
            const double rawGain = (eGoal <= eFloor * 0.25)
                                       ? minGainLin
                                       : std::sqrt(std::max(0.0, eGoal) / eCurr);
            bandGain[static_cast<std::size_t>(b)] = std::clamp(rawGain, minGainLin, maxGainLin);
        }

        // Apply interpolated real gain identically to L and R complex bins (preserves phase & stereo!)
        for (int k = 1; k < kStftBins; ++k) {
            const auto& bw = erbMap.bins[static_cast<std::size_t>(k)];
            if (!bw.active) continue;
            const double g = bw.w0 * bandGain[static_cast<std::size_t>(bw.b0)] +
                             bw.w1 * bandGain[static_cast<std::size_t>(bw.b1)];
            specL[static_cast<std::size_t>(f)][static_cast<std::size_t>(k)] *= g;
            if (chs == 2) specR[static_cast<std::size_t>(f)][static_cast<std::size_t>(k)] *= g;
        }
    }

    // 5. Overlap-add synthesis with sqrt-Hann & exact window-squared normalization (SOUND-P3 §4.1)
    drum::Channels out(static_cast<std::size_t>(chs), drum::Signal(static_cast<std::size_t>(outLen), 0.0));
    std::vector<double> normSum(static_cast<std::size_t>(outLen), 0.0);
    std::vector<C> ifftBuf(kStftSize);

    for (int f = 0; f < numFrames; ++f) {
        if (cancel && (f & 15) == 0) cancel->throwIfCancelled();
        const int start = f * kStftHop - pad;
        for (int i = 0; i < kStftSize; ++i) {
            const int idx = start + i;
            if (idx >= 0 && idx < outLen) {
                const double w = win[static_cast<std::size_t>(i)];
                normSum[static_cast<std::size_t>(idx)] += w * w;
            }
        }
        for (int c = 0; c < chs; ++c) {
            const auto& sp = (c == 0) ? specL[static_cast<std::size_t>(f)]
                                      : specR[static_cast<std::size_t>(f)];
            ifftBuf[0] = sp[0];
            ifftBuf[kStftSize / 2] = sp[kStftSize / 2];
            for (int k = 1; k < kStftSize / 2; ++k) {
                ifftBuf[static_cast<std::size_t>(k)] = sp[static_cast<std::size_t>(k)];
                ifftBuf[static_cast<std::size_t>(kStftSize - k)] = std::conj(sp[static_cast<std::size_t>(k)]);
            }
            fftRadix2Local(ifftBuf, true); // already divides by kStftSize!
            auto& dst = out[static_cast<std::size_t>(c)];
            for (int i = 0; i < kStftSize; ++i) {
                const int idx = start + i;
                if (idx >= 0 && idx < outLen) {
                    dst[static_cast<std::size_t>(idx)] +=
                        ifftBuf[static_cast<std::size_t>(i)].real() * win[static_cast<std::size_t>(i)];
                }
            }
        }
    }

    for (int i = 0; i < outLen; ++i) {
        const double d = normSum[static_cast<std::size_t>(i)];
        if (d > 1e-12) {
            const double inv = 1.0 / d;
            for (int c = 0; c < chs; ++c) {
                out[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] *= inv;
            }
        }
    }
    return out;
}

} // namespace

PreparedShot applyShotShape(const PreparedShot& inputShot, const MacroSettings& userSettings,
                            const ShapeInputContext& ctx, core::CancelToken* cancel,
                            std::atomic<size_t>* measurementCalls) {
    PreparedShot out = inputShot;
    out.settings = userSettings;
    out.settingsHash = userSettings.hash();
    out.shapeVersion = std::string(shapeVersionString(ctx.version));

    // Exact neutral bypass (XY=(0,0), Character=0.5) or off-v0 -> ZERO PCM modification (SOUND-P3 §1)!
    if (ctx.version == ShapeVersion::OffV0 || isNeutralShape(userSettings)) {
        return out;
    }
    if (inputShot.pcm.empty() || inputShot.pcm[0].empty() || inputShot.peak <= 1e-9 ||
        inputShot.activeRms <= 1e-9 || inputShot.sampleRate <= 0) {
        return out;
    }

    if (cancel) cancel->throwIfCancelled();

    const int fs = inputShot.sampleRate;
    const int chs = static_cast<int>(inputShot.pcm.size());
    const int n = static_cast<int>(inputShot.pcm[0].size());
    const int lead = std::clamp(inputShot.leadFrames, 0, n);

    // Attack protection window: 4ms base, up to 8ms when Punch is high (SOUND-P3 §3.1).
    const double protectMs = 4.0 + 4.0 * std::clamp((userSettings.punch - 0.5) * 2.0, 0.0, 1.0);
    const int protectFrames = static_cast<int>(std::llround(protectMs * static_cast<double>(fs) / 1000.0));
    if (n - lead <= protectFrames + 8) {
        return out; // shorter than protection window -> bypass cleanly!
    }

    const int validObsFrames =
        (ctx.validObsFrames > 0) ? std::min(n - lead, ctx.validObsFrames) : (n - lead);

    // 1. Exact per-channel 180 Hz causal split: lo = LP(x), hi = x - lo (lo + hi == x!).
    const double alpha180 = 1.0 - std::exp(-2.0 * pi * 180.0 / static_cast<double>(fs));
    drum::Channels lo(static_cast<std::size_t>(chs), drum::Signal(static_cast<std::size_t>(n), 0.0));
    drum::Channels hi(static_cast<std::size_t>(chs), drum::Signal(static_cast<std::size_t>(n), 0.0));
    for (int c = 0; c < chs; ++c) {
        double z = 0.0;
        const auto& src = inputShot.pcm[static_cast<std::size_t>(c)];
        auto& dstLo = lo[static_cast<std::size_t>(c)];
        auto& dstHi = hi[static_cast<std::size_t>(c)];
        for (int i = 0; i < n; ++i) {
            const double x = src[static_cast<std::size_t>(i)];
            z += alpha180 * (x - z);
            dstLo[static_cast<std::size_t>(i)] = z;
            dstHi[static_cast<std::size_t>(i)] = x - z;
        }
    }

    const auto wMat = core::materialWeights(userSettings.materialX, userSettings.materialY);

    // 2. Source-driven low body processing (P3.2)
    const drum::Channels shapedLo =
        shapeLowBody(lo, fs, lead, validObsFrames, protectFrames, userSettings, wMat, ctx);
    if (cancel) cancel->throwIfCancelled();

    // 3. 32-ERB perceptual time-frequency shaping on hi (P3.3)
    const drum::Channels shapedHi =
        shapeHighErbMap(hi, fs, lead, validObsFrames, protectFrames, userSettings, wMat, cancel);
    if (cancel) cancel->throwIfCancelled();

    // 4. Combine delta with attack protection + short tail-end delta closure (SOUND-P3 §5)
    drum::Channels delta(static_cast<std::size_t>(chs), drum::Signal(static_cast<std::size_t>(n), 0.0));
    const int tailClose = std::max(8, fs * 3 / 1000);
    for (int i = 0; i < n; ++i) {
        const double msFromImpact = 1000.0 * static_cast<double>(i - lead) / static_cast<double>(fs);
        double endFade = 1.0;
        const int rem = n - 1 - i;
        if (rem < tailClose) {
            const double u = static_cast<double>(rem) / static_cast<double>(tailClose);
            endFade = 0.5 - 0.5 * std::cos(pi * u);
        }
        for (int c = 0; c < chs; ++c) {
            const double x = inputShot.pcm[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)];
            const double comb = combineShape(
                x, lo[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)],
                hi[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)],
                shapedLo[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)],
                shapedHi[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)],
                msFromImpact, protectMs);
            const double d = (comb - x) * endFade;
            if (!std::isfinite(d)) {
                throw core::EngineError(core::ErrorCode::InvalidPcm, "Non-finite sample in P3 shot shaping");
            }
            delta[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] = d;
        }
    }

    // 5. Output safety: tame excessive delta loudness / peak BEFORE touching original attack (SOUND-P3 §5)!
    double deltaScale = 1.0;
    drum::Channels combined(static_cast<std::size_t>(chs), drum::Signal(static_cast<std::size_t>(n), 0.0));
    auto buildCombined = [&](double ds) {
        for (int c = 0; c < chs; ++c) {
            for (int i = 0; i < n; ++i) {
                combined[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] =
                    inputShot.pcm[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] +
                    ds * delta[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)];
            }
        }
    };

    buildCombined(deltaScale);
    const double shapedRms = activeRms100msLocal(combined, fs, lead);
    if (shapedRms > inputShot.activeRms * 1.45 && shapedRms > 1e-8) {
        deltaScale *= std::clamp((inputShot.activeRms * 1.45) / shapedRms, 0.25, 1.0);
        buildCombined(deltaScale);
    }

    // Reduce excessive delta to keep <= 0.95 peak without attenuating protected attack when possible!
    const double rawPk = peakLocal(combined);
    if (rawPk > 0.95) {
        double neededScale = deltaScale;
        for (int c = 0; c < chs; ++c) {
            for (int i = 0; i < n; ++i) {
                const double x = inputShot.pcm[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)];
                const double d = delta[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)];
                if (std::abs(x + neededScale * d) > 0.95 && std::abs(d) > 1e-9) {
                    const double room = std::max(0.0, 0.95 - std::abs(x));
                    neededScale = std::min(neededScale, room / std::abs(d));
                }
            }
        }
        deltaScale = std::clamp(neededScale, 0.0, deltaScale);
        buildCombined(deltaScale);
        const double afterPk = peakLocal(combined);
        if (afterPk > 0.95 && afterPk > 0.0) {
            const double g = 0.95 / afterPk;
            for (auto& ch : combined) for (double& v : ch) v *= g;
        }
    }

    // 6. Final re-measurement from shaped PCM (excluding pre-roll & zero-padding!)
    out.pcm = std::move(combined);
    out.lengthFrames = n;
    out.activeRms = activeRms100msLocal(out.pcm, fs, lead);
    out.peak = peakLocal(out.pcm);
    if (measurementCalls) ++*measurementCalls;
    out.renderedFeatures = analysis::measureEvent(out.pcm, fs, lead, std::max(1, validObsFrames));
    return out;
}

} // namespace d2::rendering
