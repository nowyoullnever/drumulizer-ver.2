#include "rendering.hpp"
#include "json.hpp"
#include "sha256.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <deque>
#include <fstream>
#include <iomanip>
#include <limits>
#include <numbers>
#include <sstream>
#include <unordered_map>

namespace d2::rendering {
namespace {

constexpr double pi = std::numbers::pi;
using C = std::complex<double>;

double activeRms100ms(const drum::Channels& chs, int fs) {
    if (chs.empty()) return 0.0;
    const int from = fs / 500;
    const int len = static_cast<int>(chs[0].size());
    const int to = std::min(len, from + fs / 10);
    if (to <= from) return 0.0;
    double sum = 0.0;
    for (const auto& ch : chs) {
        for (int i = from; i < to; ++i) sum += ch[static_cast<std::size_t>(i)] * ch[static_cast<std::size_t>(i)];
    }
    return std::sqrt(sum / static_cast<double>(chs.size()) / static_cast<double>(to - from));
}

double bufferPeak(const drum::Channels& chs) noexcept {
    double p = 0.0;
    for (const auto& ch : chs) {
        for (double v : ch) p = std::max(p, std::abs(v));
    }
    return p;
}

void applyStereoPeakCap(drum::Channels& chs, double cap = 0.95) noexcept {
    const double p = bufferPeak(chs);
    if (p > cap && p > 0.0) {
        const double g = cap / p;
        for (auto& ch : chs) {
            for (double& v : ch) v *= g;
        }
    }
}

void validateMacro(const MacroSettings& s) {
    for (double v : {s.identity, s.punch, s.decay, s.character, s.dirt}) {
        if (!std::isfinite(v) || v < 0.0 || v > 1.0) {
            throw core::EngineError(core::ErrorCode::InputInvalid, "Macro value out of [0, 1]");
        }
    }
    if (!std::isfinite(s.materialX) || !std::isfinite(s.materialY)) {
        throw core::EngineError(core::ErrorCode::InputInvalid, "Material XY must be finite");
    }
}

void fftRadix2(std::vector<C>& a, bool inverse) {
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

// Simple 2-pole resonant bandpass (bounded Q, guaranteed stable, zero output on silence).
struct Biquad {
    double b0 = 0, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    double z1 = 0, z2 = 0;

    void setBandpass(double fc, double fs, double q) noexcept {
        fc = std::clamp(fc, 40.0, fs * 0.42);
        q = std::clamp(q, 0.7, 12.0);
        const double w0 = 2.0 * pi * fc / fs;
        const double alpha = std::sin(w0) / (2.0 * q);
        const double cosw = std::cos(w0);
        const double a0 = 1.0 + alpha;
        b0 = alpha / a0;
        b1 = 0.0;
        b2 = -alpha / a0;
        a1 = (-2.0 * cosw) / a0;
        a2 = (1.0 - alpha) / a0;
    }

    double process(double x) noexcept {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

struct OnePoleLP {
    double a = 0.0;
    double z = 0.0;
    void setCutoff(double fc, double fs) noexcept {
        const double x = std::exp(-2.0 * pi * std::clamp(fc, 20.0, fs * 0.45) / fs);
        a = x;
    }
    double process(double x) noexcept {
        z = (1.0 - a) * x + a * z;
        return z;
    }
};

// Mechanical: damped local-peak resonator derived from S itself (MX-08).
drum::Channels applyMechanical(const drum::Channels& baseS, const drum::Channels& cRef, int fs,
                               double character) {
    const int len = static_cast<int>(cRef[0].size());
    drum::Channels out = cRef;
    // Estimate dominant energy frequency band from S via zero-crossing rate (bounded, source-driven).
    double zc = 0.0;
    double energy = 0.0;
    for (int i = 1; i < len; ++i) {
        const double s0 = baseS[0][static_cast<std::size_t>(i - 1)];
        const double s1 = baseS[0][static_cast<std::size_t>(i)];
        energy += s1 * s1;
        if ((s0 >= 0.0 && s1 < 0.0) || (s0 < 0.0 && s1 >= 0.0)) zc += 1.0;
    }
    if (energy < 1e-14) return out;
    const double estHz =
        std::clamp((zc * 0.5 * static_cast<double>(fs)) / static_cast<double>(std::max(1, len)),
                   110.0, 1800.0);
    const double q = 3.5 + character * 5.0; // bounded Q <= 8.5, never self-oscillates
    const double mix = 0.35 + character * 0.30;

    for (std::size_t c = 0; c < cRef.size(); ++c) {
        Biquad r1, r2;
        r1.setBandpass(estHz, fs, q);
        r2.setBandpass(estHz * 1.498, fs, q * 0.9); // subtle source-anchored harmonic body
        for (int i = 0; i < len; ++i) {
            const double exc = baseS[c][static_cast<std::size_t>(i)];
            const double res = 0.65 * r1.process(exc) + 0.35 * r2.process(exc);
            out[c][static_cast<std::size_t>(i)] =
                (1.0 - mix * 0.35) * cRef[c][static_cast<std::size_t>(i)] + mix * res;
        }
    }
    return out;
}

// Digital: short-window micro-stepped N texture while preserving early T transient untouched (MX-08).
drum::Channels applyDigital(const std::vector<drum::Parts>& parts, int fs, int hit,
                            const drum::Channels& cRef, double character, double decay) {
    const int len = static_cast<int>(cRef[0].size());
    const int lead = fs / 500;
    const int guardFrames = static_cast<int>(0.018 * fs); // keep early T intact
    const int holdStep = std::max(2, static_cast<int>(2 + character * 10.0));
    drum::Channels out = cRef;
    for (std::size_t c = 0; c < parts.size(); ++c) {
        double held = 0.0;
        for (int i = 0; i < len; ++i) {
            const int j = hit + i - lead;
            if (j < 0 || j >= static_cast<int>(parts[c].n.size())) continue;
            if (i < lead + guardFrames) continue; // T/attack stays crisp
            if ((i - lead) % holdStep == 0) {
                held = parts[c].n[static_cast<std::size_t>(j)];
            }
            const double sec = double(std::max(0, i - lead)) / fs;
            const double env = std::exp(-sec / (0.012 + 0.120 * decay));
            const double fade = std::clamp(
                std::min(i / (0.0004 * fs), (len - 1 - i) / (0.002 * fs)), 0.0, 1.0);
            const double blend = 0.45 + 0.40 * character;
            out[c][static_cast<std::size_t>(i)] =
                cRef[c][static_cast<std::size_t>(i)] +
                fade * env * blend * (held - parts[c].n[static_cast<std::size_t>(j)]);
        }
    }
    return out;
}

// Degraded: spectral color attenuation separated from DIRT nonlinearity (MX-04, MX-08).
drum::Channels applyDegraded(const drum::Channels& cRef, int fs, double character, double dirt) {
    const int len = static_cast<int>(cRef[0].size());
    drum::Channels out = cRef;
    const double lpCut = 6500.0 - character * 4200.0; // tone color only, independent of DIRT
    const double levels = std::max(4.0, 64.0 - dirt * 56.0);
    const double drive = 1.0 + dirt * 4.5;
    for (std::size_t c = 0; c < cRef.size(); ++c) {
        OnePoleLP lp;
        lp.setCutoff(lpCut, fs);
        for (int i = 0; i < len; ++i) {
            double x = lp.process(cRef[c][static_cast<std::size_t>(i)]);
            if (dirt > 0.0) {
                // Separate controlled nonlinearity when DIRT > 0 only (MX-04).
                const double sat = std::tanh(x * drive) / std::tanh(drive);
                const double quant = std::round(sat * levels) / levels;
                x = (1.0 - dirt) * x + dirt * quant;
            }
            out[c][static_cast<std::size_t>(i)] = x;
        }
    }
    return out;
}

// Alien: smooth real-signal spectral bin shift on S/N with conjugate symmetry (MX-08).
drum::Channels applyAlien(const drum::Channels& cRef, int fs, double character) {
    const int len = static_cast<int>(cRef[0].size());
    const int nFft = 512;
    const int hop = 128;
    const int shiftBins = static_cast<int>(std::round((character - 0.15) * 6.0));
    if (shiftBins == 0) return cRef;

    drum::Signal win(nFft, 0.0);
    for (int i = 0; i < nFft; ++i) win[static_cast<std::size_t>(i)] = 0.5 - 0.5 * std::cos(2.0 * pi * i / nFft);

    drum::Channels out(cRef.size(), drum::Signal(static_cast<std::size_t>(len), 0.0));
    drum::Signal norm(static_cast<std::size_t>(len), 0.0);
    std::vector<C> buf(nFft);
    std::vector<C> shifted(nFft);

    const int frames = (len + hop - 1) / hop + 1;
    for (int f = 0; f < frames; ++f) {
        const int begin = f * hop - nFft / 2;
        for (int i = 0; i < nFft; ++i) {
            const int idx = begin + i;
            if (idx >= 0 && idx < len) {
                norm[static_cast<std::size_t>(idx)] +=
                    win[static_cast<std::size_t>(i)] * win[static_cast<std::size_t>(i)];
            }
        }
        for (std::size_t c = 0; c < cRef.size(); ++c) {
            for (int i = 0; i < nFft; ++i) {
                const int idx = begin + i;
                buf[static_cast<std::size_t>(i)] =
                    (idx >= 0 && idx < len)
                        ? cRef[c][static_cast<std::size_t>(idx)] * win[static_cast<std::size_t>(i)]
                        : 0.0;
            }
            fftRadix2(buf, false);
            std::fill(shifted.begin(), shifted.end(), C(0.0, 0.0));
            // Keep DC and low fundamental stable, gently shift upper bins with conjugate symmetry.
            const int bins = nFft / 2 + 1;
            const int keepLow = std::max(4, static_cast<int>(250.0 * nFft / fs));
            for (int k = 0; k < bins; ++k) {
                if (k < keepLow) {
                    shifted[static_cast<std::size_t>(k)] = buf[static_cast<std::size_t>(k)];
                } else {
                    const int dst = k + shiftBins;
                    if (dst >= keepLow && dst < bins - 1) {
                        shifted[static_cast<std::size_t>(dst)] += buf[static_cast<std::size_t>(k)];
                    }
                }
            }
            for (int k = 1; k < nFft / 2; ++k) {
                shifted[static_cast<std::size_t>(nFft - k)] =
                    std::conj(shifted[static_cast<std::size_t>(k)]);
            }
            fftRadix2(shifted, true);
            for (int i = 0; i < nFft; ++i) {
                const int idx = begin + i;
                if (idx >= 0 && idx < len && norm[static_cast<std::size_t>(idx)] > 1e-12) {
                    out[c][static_cast<std::size_t>(idx)] +=
                        shifted[static_cast<std::size_t>(i)].real() *
                        win[static_cast<std::size_t>(i)];
                }
            }
        }
    }
    for (std::size_t c = 0; c < out.size(); ++c) {
        for (int i = 0; i < len; ++i) {
            if (norm[static_cast<std::size_t>(i)] > 1e-12) {
                out[c][static_cast<std::size_t>(i)] /= norm[static_cast<std::size_t>(i)];
            }
            // Preserve crisp very-early attack (0..3ms) so hit timing never smears.
            const int lead = fs / 500;
            if (i >= lead && i < lead + fs / 333) {
                out[c][static_cast<std::size_t>(i)] =
                    0.5 * out[c][static_cast<std::size_t>(i)] +
                    0.5 * cRef[c][static_cast<std::size_t>(i)];
            }
        }
    }
    // Check if silent input stays silent.
    if (bufferPeak(cRef) == 0.0) {
        for (auto& ch : out) std::fill(ch.begin(), ch.end(), 0.0);
    }
    return out;
}

// Extract aligned S signal slice matching preview window [hit-lead .. hit-lead+length).
drum::Channels extractAlignedS(const std::vector<drum::Parts>& parts, int fs, int hit, int len) {
    const int lead = fs / 500;
    drum::Channels s(parts.size(), drum::Signal(static_cast<std::size_t>(len), 0.0));
    for (std::size_t c = 0; c < parts.size(); ++c) {
        for (int i = 0; i < len; ++i) {
            const int j = hit + i - lead;
            if (j >= 0 && j < static_cast<int>(parts[c].s.size())) {
                s[c][static_cast<std::size_t>(i)] = parts[c].s[static_cast<std::size_t>(j)];
            }
        }
    }
    return s;
}

double envelopeAt(const analysis::TargetEvent &, int, double);
const analysis::TargetEvent &observation(const analysis::TargetEvent &, double, analysis::TargetEvent &);

// Gains are shared by both channels. A multiplicative ramp is linear in dB.
drum::Channels shapeByTargetEvent(const drum::Channels &src, int fs, int lead,
                                  const analysis::TargetEvent &target, double fidelity,
                                  const analysis::TargetEvent &source, double &minDb, double &maxDb) {
    drum::Channels out = src;
    if (fidelity == 0) {
        for (auto &ch : out)
            for (double &v : ch)
                v *= target.strength;
        return out;
    }
    const double observedMs =
        target.observedMs > 0 ? std::min(source.observedMs, target.observedMs) : source.observedMs;
    analysis::TargetEvent srcSlice, tgtSlice;
    const auto &a = observation(source, observedMs, srcSlice);
    const auto &b = observation(target, observedMs, tgtSlice);
    auto control = [&](int band, double ms) {
        constexpr double floor = 1e-4;
        const double sp = a.bandEnergy[band], tp = b.bandEnergy[band];
        if (sp <= 0 || ms >= observedMs + 5)
            return 0.0;
        const double t = std::min(ms, std::max(0., observedMs - 0.001));
        double db = tp > 0 ? 10 * std::log10(tp / sp) : -12.;
        bool allowBoost = sp > floor*floor && tp > floor*floor;
        double temporal = 0;
        if (!a.bandEnvNorm.empty() && !b.bandEnvNorm.empty()) {
            double sa = envelopeAt(a, band, t), ta = envelopeAt(b, band, t);
            temporal = envelopeDeltaDb(sa,ta);
            allowBoost = allowBoost && sa > floor && ta > floor;
        } else if (a.bandDecayMeasured[band] && b.bandDecayMeasured[band] && a.bandDecayMs[band] > 0 &&
                   b.bandDecayMs[band] > 0) {
            size_t peak = 0;
            for (size_t n = 1; n < a.bandEnvNorm.size(); ++n)
                if (a.bandEnvNorm[n][band] > a.bandEnvNorm[peak][band])
                    peak = n;
            temporal = 20 * std::max(0., t - peak * a.envHopMs) *
                       (1 / a.bandDecayMs[band] - 1 / b.bandDecayMs[band]);
        }
        db += std::clamp(t / 5., 0., 1.) * temporal;
        db = fidelity * std::clamp(db, -12., allowBoost ? 6. : 0.) * std::clamp((observedMs + 5 - ms) / 5., 0., 1.);
        minDb = std::min(minDb, db);
        maxDb = std::max(maxDb, db);
        return db;
    };
    const int hop = std::max(1, fs / 200);
    std::array<std::array<OnePoleLP, 3>, 2> filters{};
    for (auto &bank : filters) {
        bank[0].setCutoff(180, fs);
        bank[1].setCutoff(800, fs);
        bank[2].setCutoff(3500, fs);
    }
    std::array<double, 4> gain{}, step{};
    for (int i = 0; i < static_cast<int>(src.front().size()); ++i) {
        int age = std::max(0, i - lead);
        if (i == 0 || (i >= lead && age % hop == 0)) {
            for (int k = 0; k < 4; ++k) {
                double db = control(k, 1000. * age / fs);
                gain[k] = std::pow(10., db / 20);
                step[k] = i < lead
                              ? 1.
                              : std::pow(10., (control(k, 1000. * (age + hop) / fs) - db) / (20 * hop));
            }
        }
        for (size_t ch = 0; ch < src.size(); ++ch) {
            const double x = src[ch][i];
            auto &bank = filters[ch];
            double lo = bank[0].process(x), mid = bank[1].process(x), hi = bank[2].process(x);
            out[ch][i] = target.strength * (gain[0] * lo + gain[1] * (mid - lo) + gain[2] * (hi - mid) +
                                            gain[3] * (x - hi));
        }
        for (int k = 0; k < 4; ++k)
            gain[k] *= step[k];
    }
    return out;
}

} // namespace

VariantSet renderABCDVariants(const analysis::CandidateWindow& w,
                              const std::vector<drum::Parts>& parts, int fs,
                              const drum::Settings& settings, int lengthFrames) {
    const int lead = fs / 500;
    const int count = (lengthFrames > 0) ? lengthFrames : (fs / 5);
    auto c = core::ref::preview(parts, fs, w.hit, count, settings);

    VariantSet vs;
    vs.buffers = {c, c, c, c};
    vs.lengthFrames = count;
    vs.leadFrames = lead;

    for (std::size_t ch = 0; ch < parts.size(); ++ch) {
        const auto& q = parts[ch];
        for (int i = 0; i < count; ++i) {
            const int j = w.hit + i - lead;
            if (j < 0) continue;
            const double t = double(std::max(0, i - lead)) / fs;
            const double f = std::clamp(
                std::min(i / (0.0004 * fs), (count - 1 - i) / (0.002 * fs)), 0.0, 1.0);
            const double a = std::exp(-t / (0.020 + 0.160 * settings.decay));
            const double b = std::exp(-t / (0.010 + 0.120 * settings.decay));
            vs.buffers[0][ch][static_cast<std::size_t>(i)] =
                f * w.pcm[ch][static_cast<std::size_t>(j)];
            vs.buffers[1][ch][static_cast<std::size_t>(i)] =
                a * vs.buffers[0][ch][static_cast<std::size_t>(i)];
            vs.buffers[3][ch][static_cast<std::size_t>(i)] =
                f * (a * ((1.0 + 0.75 * settings.punch) * q.t[static_cast<std::size_t>(j)] +
                          (0.15 + 0.85 * settings.identity) * q.s[static_cast<std::size_t>(j)]) +
                     (0.65 + 0.35 * settings.identity) * b * q.n[static_cast<std::size_t>(j)]);
        }
    }

    for (std::size_t k = 0; k < 4; ++k) {
        vs.rawPeaks[k] = bufferPeak(vs.buffers[k]);
        vs.rawRms[k] = activeRms100ms(vs.buffers[k], fs);
    }
    return vs;
}

AuditionResult matchAuditionLoudness(const VariantSet& prod, int fs) {
    AuditionResult res;
    res.matched = prod.buffers;
    if ((fs != 44100 && fs != 48000) || prod.buffers[0].empty()) {
        res.valid = false;
        return res;
    }

    std::array<double, 4> rms{};
    for (std::size_t k = 0; k < 4; ++k) {
        rms[k] = activeRms100ms(res.matched[k], fs);
        if (!std::isfinite(rms[k]) || rms[k] < 1e-8) {
            res.valid = false;
            return res;
        }
        for (const auto& ch : res.matched[k]) {
            for (double v : ch) {
                if (!std::isfinite(v)) {
                    throw core::EngineError(core::ErrorCode::InvalidPcm,
                                            "Non-finite sample in audition set");
                }
            }
        }
    }

    const double base = *std::min_element(rms.begin(), rms.end());
    double peak = 0.0;
    for (std::size_t k = 0; k < 4; ++k) {
        res.matchedGains[k] = base / rms[k];
        for (const auto& ch : res.matched[k]) {
            for (double v : ch) peak = std::max(peak, std::abs(v * res.matchedGains[k]));
        }
    }
    const double ceilScale = (peak > 0.95 && peak > 0.0) ? (0.95 / peak) : 1.0;
    for (std::size_t k = 0; k < 4; ++k) {
        res.matchedGains[k] *= ceilScale;
        for (auto& ch : res.matched[k]) {
            for (double& v : ch) v *= res.matchedGains[k];
        }
    }
    res.valid = true;
    return res;
}

drum::Channels renderSingleDirection(const analysis::CandidateWindow& w,
                                     const std::vector<drum::Parts>& parts, int fs,
                                     MaterialDirection dir, double amount,
                                     const MacroSettings& baseSettings, int lengthFrames) {
    validateMacro(baseSettings);
    const int count = (lengthFrames > 0) ? lengthFrames : (fs / 5);
    const auto cRef = core::ref::preview(parts, fs, w.hit, count, baseSettings.toLabSettings());
    if (bufferPeak(cRef) == 0.0 || amount <= 0.0 || dir == MaterialDirection::Auto) {
        return cRef;
    }

    drum::Channels wet = cRef;
    switch (dir) {
    case MaterialDirection::Auto: break;
    case MaterialDirection::Mechanical: {
        const auto sAligned = extractAlignedS(parts, fs, w.hit, count);
        wet = applyMechanical(sAligned, cRef, fs, baseSettings.character);
        break;
    }
    case MaterialDirection::Digital:
        wet = applyDigital(parts, fs, w.hit, cRef, baseSettings.character, baseSettings.decay);
        break;
    case MaterialDirection::Degraded:
        wet = applyDegraded(cRef, fs, baseSettings.character, baseSettings.dirt);
        break;
    case MaterialDirection::Alien:
        wet = applyAlien(cRef, fs, baseSettings.character);
        break;
    }

    const double mix = std::clamp(amount, 0.0, 1.0);
    drum::Channels out = cRef;
    for (std::size_t c = 0; c < out.size(); ++c) {
        for (int i = 0; i < count; ++i) {
            out[c][static_cast<std::size_t>(i)] =
                (1.0 - mix) * cRef[c][static_cast<std::size_t>(i)] +
                mix * wet[c][static_cast<std::size_t>(i)];
        }
    }
    applyStereoPeakCap(out, 0.95);
    return out;
}

std::string MacroSettings::hash() const {
    std::ostringstream os;
    os << std::setprecision(9) << identity << "|" << punch << "|" << decay << "|" << character
       << "|" << dirt << "|" << materialX << "|" << materialY;
    return core::Sha256::hashString(os.str());
}

double envelopeDeltaDb(double source, double target) noexcept {
    constexpr double floor = 1e-4;
    if (!std::isfinite(source) || !std::isfinite(target) || source <= floor || target < 0.)
        return 0.;
    return 20. * std::log10(std::clamp(target, floor, 1.) / std::min(source, 1.));
}

double validateFidelity(double x) {
    if (!std::isfinite(x) || x < 0.0 || x > 1.0) {
        throw core::EngineError(core::ErrorCode::FidelityInvalid,
                                "FIDELITY must be in [0.0, 1.0] (use 0.70, not 70)");
    }
    return x;
}

int shotLengthForDecay(int fs, double decay) noexcept {
    const double d = std::clamp(std::isfinite(decay) ? decay : 0.4, 0.0, 1.0);
    const double ms = (d <= 0.4) ? 200.0 : (200.0 + (d - 0.4) / 0.6 * 300.0);
    return std::max(fs / 5, static_cast<int>(std::llround(ms * static_cast<double>(fs) / 1000.0)));
}

PreparedShot prepareShot(const std::string &candidateId, const std::string &sourceFingerprint,
                         bool attack, const analysis::CandidateWindow &w,
                         const std::vector<drum::Parts> &parts, int fs, const MacroSettings &settings,
                         const analysis::TimbreFeatures &timbre, int lengthFrames,
                         std::atomic<size_t> *measurementCalls) {
    validateMacro(settings);
    const int lead = fs / 500;
    const int desiredLen = (lengthFrames > 0) ? lengthFrames : shotLengthForDecay(fs, settings.decay);
    const int availAfterLead =
        (!parts.empty() && !parts[0].s.empty())
            ? (static_cast<int>(parts[0].s.size()) - w.hit + lead)
            : desiredLen;
    const int count = std::max(lead + fs / 500 + 1, std::min(desiredLen, availAfterLead));

    PreparedShot shot;
    shot.candidateId = candidateId;
    shot.sourceFingerprint = sourceFingerprint;
    shot.sampleRate = fs;
    shot.channels = static_cast<int>(parts.size());
    shot.impactFrame = w.base + w.hit;
    shot.leadFrames = lead;
    shot.lengthFrames = count;
    shot.latencyFrames = 0;
    shot.settingsHash = settings.hash();
    shot.attack = attack;
    shot.timbre = timbre;
    shot.pcm = renderMaterial(w, parts, fs, settings, count);
    shot.settings = settings;
    if (measurementCalls)
        ++*measurementCalls;
    shot.renderedFeatures = analysis::measureEvent(
        shot.pcm, fs, lead,
        std::min(count - lead, parts.empty() ? 0
                                             : static_cast<int>(parts.front().s.size()) - w.hit -
                                                   w.zeroPadTailFrames));
    shot.activeRms = activeRms100ms(shot.pcm, fs);
    shot.peak = bufferPeak(shot.pcm);
    return shot;
}

drum::Channels renderMaterial(const analysis::CandidateWindow& w,
                              const std::vector<drum::Parts>& parts, int fs,
                              const MacroSettings& settings, int lengthFrames) {
    validateMacro(settings);
    const int count = (lengthFrames > 0) ? lengthFrames : shotLengthForDecay(fs, settings.decay);
    const auto cRef = core::ref::preview(parts, fs, w.hit, count, settings.toLabSettings());
    if (bufferPeak(cRef) == 0.0) return cRef; // silence stays exact silence (PR-04)

    const auto weights = core::materialWeights(settings.materialX, settings.materialY);
    const bool centerAuto = (weights[0] >= 1.0 - 1e-12 && settings.dirt <= 0.0);
    if (centerAuto && std::abs(settings.character - 0.5) <= 1e-6) {
        return cRef; // exact Lab C passthrough at default AUTO center with DIRT=0 (MX-04, MX-05)
    }

    const auto sAligned = extractAlignedS(parts, fs, w.hit, count);
    drum::Channels out(cRef.size(), drum::Signal(static_cast<std::size_t>(count), 0.0));
    auto addWeighted = [&](const drum::Channels& buf, double wt) {
        if (wt <= 0.0) return;
        for (std::size_t c = 0; c < out.size(); ++c) {
            for (int i = 0; i < count; ++i) {
                out[c][static_cast<std::size_t>(i)] +=
                    wt * buf[c][static_cast<std::size_t>(i)];
            }
        }
    };

    if (centerAuto) {
        const double charDelta = settings.character - 0.5;
        if (charDelta < 0.0) {
            const double tAmt = -charDelta * 2.0;
            const int lead = fs / 500;
            for (std::size_t c = 0; c < out.size(); ++c) {
                for (int i = 0; i < count; ++i) {
                    const double sec = double(std::max(0, i - lead)) / fs;
                    const double damp = std::exp(-sec / (0.045 + (1.0 - tAmt) * 0.14));
                    out[c][static_cast<std::size_t>(i)] =
                        cRef[c][static_cast<std::size_t>(i)] * ((1.0 - tAmt * 0.55) + tAmt * 0.55 * damp);
                }
            }
        } else {
            const double eAmt = charDelta * 2.0;
            const auto alienBuf = applyAlien(cRef, fs, 0.35 + 0.65 * eAmt);
            addWeighted(cRef, 1.0 - eAmt * 0.6);
            addWeighted(alienBuf, eAmt * 0.6);
        }
    } else {
        addWeighted(cRef, weights[0]);
        if (weights[1] > 0.0) addWeighted(applyMechanical(sAligned, cRef, fs, settings.character), weights[1]);
        if (weights[2] > 0.0) addWeighted(applyDigital(parts, fs, w.hit, cRef, settings.character, settings.decay), weights[2]);
        if (weights[3] > 0.0) addWeighted(applyDegraded(cRef, fs, settings.character, settings.dirt), weights[3]);
        if (weights[4] > 0.0) addWeighted(applyAlien(cRef, fs, settings.character), weights[4]);
    }

    if (weights[3] == 0.0 && settings.dirt > 0.0) {
        out = applyDegraded(out, fs, settings.character, settings.dirt);
    }

    applyStereoPeakCap(out, 0.95);
    return out;
}

namespace {
// Full-length comparisons borrow the measured rows. Only a shortened interval needs new statistics.
const analysis::TargetEvent &observation(const analysis::TargetEvent &input, double ms,
                                         analysis::TargetEvent &shortened) {
    if (ms <= 0 || ms >= input.observedMs || input.bandPower.empty())
        return input;
    shortened = analysis::limitObservation(input, ms);
    return shortened;
}
double envelopeAt(const analysis::TargetEvent &e, int band, double ms) {
    if (e.bandEnvNorm.empty() || !std::isfinite(e.envHopMs) || e.envHopMs <= 0 ||
        (e.observedMs > 0 && ms >= e.observedMs))
        return 0;
    double pos = ms / e.envHopMs;
    size_t i = static_cast<size_t>(pos);
    if (i >= e.bandEnvNorm.size())
        return 0;
    return std::lerp(e.bandEnvNorm[i][band],
                     e.bandEnvNorm[std::min(i + 1, e.bandEnvNorm.size() - 1)][band], pos - i);
}
}
MatchDistance compareEvents(const analysis::TargetEvent &source, const analysis::TargetEvent &target) {
    MatchDistance d;
    d.commonMs = std::min(source.observedMs, target.observedMs);
    analysis::TargetEvent srcSlice, tgtSlice;
    const auto &a = observation(source, d.commonMs, srcSlice);
    const auto &b = observation(target, d.commonMs, tgtSlice);
    double ea = 0, eb = 0, decay = 0, shape = 0;
    int nd = 0, ne = 0;
    for (int k = 0; k < 4; ++k) {
        ea += a.bandEnergy[k];
        eb += b.bandEnergy[k];
        d.terms[0] += 0.5 * std::abs(a.bandEnergy[k] - b.bandEnergy[k]);
        if (a.bandDecayMeasured[k] && b.bandDecayMeasured[k]) {
            decay += std::abs(a.bandDecayMs[k] - b.bandDecayMs[k]) /
                     std::max({1., a.bandDecayMs[k], b.bandDecayMs[k]});
            ++nd;
        }
        if (a.bandEnergy[k] <= 0 || target.bandEnergy[k] <= 0 || a.bandEnvNorm.empty() ||
            target.bandEnvNorm.size() < 2)
            continue;
        for (size_t n = 0; n < target.bandEnvNorm.size(); ++n) {
            double ms = n * target.envHopMs;
            shape += std::abs(envelopeAt(a, k, ms) -
                              (ms < d.commonMs ? envelopeAt(b, k, ms) : target.bandEnvNorm[n][k]));
            ++ne;
        }
    }
    d.valid = {ea > 0 && eb > 0, d.commonMs > 20 && a.totalEnergy > 0 && b.totalEnergy > 0, nd > 0,
               ne > 0};
    d.terms[1] = std::abs(a.attackRatio - b.attackRatio);
    if (nd)
        d.terms[2] = decay / nd;
    if (ne)
        d.terms[3] = shape / ne;
    double weight = 0;
    for (int k = 0; k < 4; ++k)
        if (d.valid[k]) {
            double w = k == 0 ? 0.4 : 0.2;
            d.score += w * d.terms[k];
            weight += w;
        }
    d.score = weight ? d.score / weight : std::numeric_limits<double>::infinity();
    return d;
}

ResynthResult renderResynth(const analysis::TargetAnalysis& target,
                            std::span<const SourceMaterial> sourcePool, int fs, double fidelity,
                            const MacroSettings& settings, core::CancelToken* cancel,
                            double variety, std::uint64_t variationSeed,
                            const TransferSurfaceProviderFn& surfaceProvider) {
    validateMacro(settings);
    fidelity = validateFidelity(fidelity); // FIX-03: strict [0, 1]
    variety = validateVariety(variety);

    ResynthResult res;
    if ((fs != 44100 && fs != 48000) || target.engineHz <= 0 || target.durationFrames <= 0 ||
        target.durationFrames > core::Frame(target.engineHz) * 180 || target.channels < 1 ||
        target.channels > 2) {
        res.status = core::ErrorCode::InputInvalid;
        res.reason = "Invalid Transfer timeline or channel count";
        return res;
    }
    const int channels = target.channels;
    const int targetHz = (target.engineHz > 0) ? target.engineHz : fs;
    const double rateRatio = static_cast<double>(fs) / static_cast<double>(targetHz);
    const auto scaleFrame = [&](core::Frame f) -> core::Frame {
        return (targetHz == fs)
                   ? f
                   : static_cast<core::Frame>(std::llround(static_cast<double>(f) * rateRatio));
    };
    const core::Frame totalFrames = std::max<core::Frame>(1, scaleFrame(target.durationFrames));
    res.pcm.assign(static_cast<std::size_t>(channels),
                   drum::Signal(static_cast<std::size_t>(totalFrames), 0.0));

    // FIX-05: distinguish TARGET_SILENT vs TARGET_NO_EVENTS.
    if (target.silent) {
        res.ok = true;
        res.status = core::ErrorCode::TargetSilent;
        res.reason = "TARGET is silent; output remains exact silence";
        return res;
    }
    if (target.events.empty()) {
        res.ok = false;
        res.status = core::ErrorCode::TargetNoEvents;
        res.reason = "TARGET is non-silent but no percussive events were detected";
        return res;
    }

    std::vector<const SourceMaterial*> usable;
    for (const auto& item : sourcePool) {
        if (!item.silent && (!item.parts.empty() || (item.prepared && !item.prepared->pcm.empty()))) {
            usable.push_back(&item);
        }
    }
    if (usable.empty()) {
        res.ok = false;
        res.status = core::ErrorCode::Silent;
        res.reason = "No non-silent SOURCE materials available; no synthetic fallback added";
        return res;
    }

    struct RenderedShot {
        const SourceMaterial* item = nullptr;
        std::string candidateId;
        std::string bodyId;
        std::string planId;
        std::string identityKey;
        std::shared_ptr<const PreparedShot> shot;
        double gain = 1.0;
    };
    auto makeShotEntry = [&](const SourceMaterial* item,
                             std::shared_ptr<const PreparedShot> shot) -> RenderedShot {
        RenderedShot rs;
        rs.item = item;
        rs.candidateId = item ? item->candidateId : shot->candidateId;
        rs.bodyId = (shot && !shot->plan.bodyId.empty()) ? shot->plan.bodyId : rs.candidateId;
        rs.planId = (shot && !shot->plan.planId.empty())
                        ? shot->plan.planId
                        : (item ? item->planId : std::string{});
        const std::string impFp = shot ? shot->imprintReport.imprintFingerprint : std::string{};
        rs.identityKey = rs.bodyId + "|" + rs.planId + "|" + impFp;
        rs.shot = std::move(shot);
        return rs;
    };

    std::vector<RenderedShot> rawShots;
    double maxShotRms = 0;
    for (const auto* item : usable) {
        if (cancel)
            cancel->throwIfCancelled();
        auto shot = item->prepared;
        if (!shot || shot->sampleRate != fs || shot->settings != settings || shot->pcm.empty()) {
            if (item->parts.empty())
                continue;
            analysis::CandidateWindow w;
            w.hit = item->localHit;
            w.zeroPadTailFrames = item->zeroPadTailFrames;
            w.base = item->impactFrame - w.hit;
            shot = std::make_shared<const PreparedShot>(
                prepareShot(item->candidateId, item->sourceFingerprint, item->attack, w, item->parts, fs,
                            settings, item->timbre));
        }
        if (shot->pcm.size() > 2 || shot->pcm.front().empty() ||
            shot->pcm.front().size() != shot->pcm.back().size() || shot->leadFrames < 0 ||
            static_cast<size_t>(shot->leadFrames) >= shot->pcm.front().size() ||
            !std::isfinite(shot->activeRms) || !std::isfinite(shot->peak))
            continue;
        maxShotRms = std::max(maxShotRms, shot->activeRms);
        rawShots.push_back(makeShotEntry(item, std::move(shot)));
    }

    constexpr double kMinAbsRms = 1e-4;
    constexpr double kMinRelRms = 0.03;
    constexpr double kNominalShotRms = 0.10;
    constexpr double kMaxShotPeak = 0.85;

    const double shotFloor = std::max(kMinAbsRms, maxShotRms * kMinRelRms);
    std::vector<RenderedShot> baseShots;
    baseShots.reserve(rawShots.size());
    for (auto& s : rawShots) {
        if (s.shot->activeRms < shotFloor || s.shot->peak <= 1e-9)
            continue;
        s.gain = std::min(kNominalShotRms / s.shot->activeRms, kMaxShotPeak / s.shot->peak);
        baseShots.push_back(std::move(s));
    }
    if (baseShots.empty()) {
        res.ok = false;
        res.status = core::ErrorCode::Silent;
        res.reason = rawShots.empty()
                         ? "Prepared shots do not match the requested settings and lack components"
                         : "All SOURCE candidates fell below usable energy floor";
        return res;
    }

    // SOUND-P5.5 A4: lazy surface variants cached once per repeated Body, shared across events.
    std::unordered_map<std::string, std::vector<RenderedShot>> lazySurfacesByBody;
    std::deque<std::string> recentBestBodies; // last 4 TARGET events
    std::string prevChosenKey;
    std::uint32_t eventOrdinal = 0;

    for (const auto& ev : target.events) {
        if (cancel) cancel->throwIfCancelled();
        if (ev.onsetFrame < 0 || ev.onsetFrame >= target.durationFrames ||
            !std::isfinite(ev.strength) || ev.strength < 0 || ev.strength > 1)
            continue;
        const core::Frame anchorFrame = scaleFrame(ev.onsetFrame);
        if (anchorFrame < 0 || anchorFrame >= totalFrames) continue;

        std::size_t bestIdx = 0;
        double bestErr = std::numeric_limits<double>::infinity();
        MatchDistance bestDist;
        std::vector<MatchDistance> allDist(baseShots.size());
        for (size_t i = 0; i < baseShots.size(); ++i) {
            auto d = compareEvents(baseShots[i].shot->renderedFeatures, ev);
            allDist[i] = d;
            if (d.score < bestErr) {
                bestErr = d.score;
                bestIdx = i;
                bestDist = d;
            }
        }
        if (!std::isfinite(bestErr))
            continue;

        const RenderedShot* chosenPtr = &baseShots[bestIdx];
        MatchDistance distance = bestDist;
        double chosenErr = bestErr;
        const std::string& bestCid = baseShots[bestIdx].candidateId;
        const std::string& bestBodyId = baseShots[bestIdx].bodyId;
        const std::string& bestPlanId = baseShots[bestIdx].planId;
        const std::string& bestKey = baseShots[bestIdx].identityKey;
        const double tol = 0.06 * variety * (1.0 - fidelity);

        const bool repeatedInLast4 =
            std::find(recentBestBodies.begin(), recentBestBodies.end(), bestBodyId) !=
            recentBestBodies.end();

        // SOUND-P5.5 A4: V==0 or Fidelity==1 always preserves exact best shot.
        // When the same best Body reappears within the last 4 TARGET events, lazily prepare
        // up to 2 surface variants (Texture/Tail first) and allow them within tolerance.
        if (variety > 1e-9 && fidelity < 1.0 - 1e-9 && tol > 0.0 && repeatedInLast4) {
            if (surfaceProvider && baseShots[bestIdx].item &&
                lazySurfacesByBody.find(bestBodyId) == lazySurfacesByBody.end()) {
                auto supplied = surfaceProvider(*baseShots[bestIdx].item, 2);
                std::vector<RenderedShot> preparedVars;
                for (const auto& sm : supplied) {
                    if (cancel) cancel->throwIfCancelled();
                    if (!sm.prepared || sm.prepared->sampleRate != fs || sm.prepared->pcm.empty()) continue;
                    if (sm.prepared->activeRms < shotFloor || sm.prepared->peak <= 1e-9) continue;
                    RenderedShot rs = makeShotEntry(nullptr, sm.prepared);
                    rs.candidateId = sm.candidateId.empty() ? bestCid : sm.candidateId;
                    rs.bodyId = bestBodyId;
                    if (!sm.planId.empty()) rs.planId = sm.planId;
                    rs.identityKey = rs.bodyId + "|" + rs.planId + "|" +
                                     rs.shot->imprintReport.imprintFingerprint;
                    if (rs.identityKey == bestKey) continue;
                    bool dupVar = false;
                    for (const auto& ex : preparedVars) {
                        if (ex.identityKey == rs.identityKey) { dupVar = true; break; }
                    }
                    if (dupVar) continue;
                    rs.gain = std::min(kNominalShotRms / rs.shot->activeRms,
                                       kMaxShotPeak / rs.shot->peak);
                    preparedVars.push_back(std::move(rs));
                    if (preparedVars.size() >= 2) break;
                }
                lazySurfacesByBody.emplace(bestBodyId, std::move(preparedVars));
            }

            struct AltPick {
                const RenderedShot* rs = nullptr;
                MatchDistance dist;
                bool isSameBodySurface = false;
            };
            std::vector<AltPick> alts;

            // 1. Lazy surface variants for bestBodyId
            if (auto it = lazySurfacesByBody.find(bestBodyId); it != lazySurfacesByBody.end()) {
                for (const auto& vs : it->second) {
                    const auto d = compareEvents(vs.shot->renderedFeatures, ev);
                    if (!std::isfinite(d.score) || d.score > bestErr + tol) continue;
                    const auto selfDist = compareEvents(vs.shot->renderedFeatures,
                                                        baseShots[bestIdx].shot->renderedFeatures);
                    if (std::isfinite(selfDist.score) && selfDist.score > 0.14 + 0.22 * variety) continue;
                    alts.push_back({&vs, d, true});
                }
            }
            // 2. Existing pool candidates (same-Body surfaces at all V > 0; other Bodies only when V > 0.25)
            for (std::size_t i = 0; i < baseShots.size(); ++i) {
                if (i == bestIdx) continue;
                if (baseShots[i].identityKey == bestKey) continue;
                if (!std::isfinite(allDist[i].score) || allDist[i].score > bestErr + tol) continue;
                const bool sameBody = (baseShots[i].bodyId == bestBodyId);
                if (variety <= 0.25 && !sameBody) continue;
                const auto selfDist = compareEvents(baseShots[i].shot->renderedFeatures,
                                                    baseShots[bestIdx].shot->renderedFeatures);
                if (std::isfinite(selfDist.score) && selfDist.score > 0.14 + 0.22 * variety) continue;
                bool already = false;
                for (const auto& a : alts) {
                    if (a.rs->identityKey == baseShots[i].identityKey) { already = true; break; }
                }
                if (!already) alts.push_back({&baseShots[i], allDist[i], sameBody});
            }

            if (!alts.empty()) {
                // Prefer alternatives different from prevChosenKey; at low V prefer same-Body surfaces!
                std::vector<std::size_t> distinctOrder;
                for (std::size_t ai = 0; ai < alts.size(); ++ai) {
                    if (alts[ai].rs->identityKey != prevChosenKey) distinctOrder.push_back(ai);
                }
                if (!distinctOrder.empty()) {
                    std::uint64_t keyHash = variationSeed ^
                                            (static_cast<std::uint64_t>(eventOrdinal) * 0x9e3779b97f4a7c15ULL);
                    for (unsigned char ch : bestBodyId) {
                        keyHash = (keyHash ^ ch) * 1099511628211ULL;
                    }
                    keyHash += 0x9e3779b97f4a7c15ULL;
                    keyHash = (keyHash ^ (keyHash >> 30)) * 0xbf58476d1ce4e5b9ULL;
                    keyHash = (keyHash ^ (keyHash >> 27)) * 0x94d049bb133111ebULL;
                    keyHash ^= (keyHash >> 31);
                    const std::size_t pickIdx =
                        distinctOrder[static_cast<std::size_t>((keyHash >> 32) % distinctOrder.size())];
                    chosenPtr = alts[pickIdx].rs;
                    distance = alts[pickIdx].dist;
                    chosenErr = distance.score;
                }
                // Otherwise (only 1 alt exists and it was just played), naturally return to base best shot!
            }
        }

        recentBestBodies.push_back(bestBodyId);
        if (recentBestBodies.size() > 4) recentBestBodies.pop_front();
        prevChosenKey = chosenPtr->identityKey;
        ++eventOrdinal;

        const auto& chosen = *chosenPtr;
        const auto& shot = *chosen.shot;
        double minDb = 0, maxDb = 0;
        const auto shaped = shapeByTargetEvent(shot.pcm, fs, shot.leadFrames, ev, fidelity,
                                               shot.renderedFeatures, minDb, maxDb);
        const int copyLen = static_cast<int>(shaped[0].size());

        // FIX-01: align impact (index == chosen.leadFrames) EXACTLY onto anchorFrame (lag = 0).
        const core::Frame rawStart = anchorFrame - shot.leadFrames;
        const int srcOffset = (rawStart < 0) ? static_cast<int>(-rawStart) : 0;
        const core::Frame dstStart = (rawStart < 0) ? 0 : rawStart;

        for (int i = srcOffset; i < copyLen; ++i) {
            const core::Frame dstIdx = dstStart + (i - srcOffset);
            if (dstIdx >= totalFrames) break;
            for (int c = 0; c < channels; ++c) {
                const std::size_t srcCh =
                    static_cast<std::size_t>(std::min(c, static_cast<int>(shaped.size()) - 1));
                res.pcm[static_cast<std::size_t>(c)][static_cast<std::size_t>(dstIdx)] +=
                    chosen.gain * shaped[srcCh][static_cast<std::size_t>(i)];
            }
        }

        res.placements.push_back({ev.onsetFrame, anchorFrame, chosen.candidateId,
                                  chosen.planId, chosenErr, ev.strength, ev.bandDecayMs,
                                  ev.bandDecayMeasured, distance, minDb, maxDb, bestCid, bestPlanId,
                                  bestErr, shot.imprintReport});
    }

    if (res.placements.empty()) {
        res.status = core::ErrorCode::NoCandidate;
        res.reason = "No comparable SOURCE and TARGET measurements";
        return res;
    }
    applyStereoPeakCap(res.pcm, 0.95);
    res.peak = bufferPeak(res.pcm);
    res.ok = true;
    res.status = core::ErrorCode::Ok;
    return res;
}

KitExportResult exportKit(const std::filesystem::path& outputDir,
                          std::span<const KitExportItem> items, io::WavFormat format,
                          const std::string& sourceFingerprint, const MacroSettings& settings,
                          bool avoidDirCollision) {
    KitExportResult result;
    if (items.empty()) {
        result.allVerified = false;
        return result;
    }

    std::filesystem::path finalDir = outputDir;
    if (avoidDirCollision && std::filesystem::exists(finalDir / "kit.json")) {
        int n = 1;
        while (std::filesystem::exists(outputDir.string() + "_" + std::to_string(n))) ++n;
        finalDir = outputDir.string() + "_" + std::to_string(n);
    }

    std::vector<const KitExportItem*> sorted;
    sorted.reserve(items.size());
    for (const auto& item : items) sorted.push_back(&item);
    std::sort(sorted.begin(), sorted.end(),
              [](const KitExportItem* a, const KitExportItem* b) { return a->candidateId < b->candidateId; });

    result.allVerified = true;
    for (std::size_t idx = 0; idx < sorted.size(); ++idx) {
        const auto* item = sorted[idx];
        std::string safeId = item->candidateId;
        for (char& ch : safeId) {
            if (ch == ':' || ch == '/' || ch == '\\' || ch == '*' || ch == '?' || ch == '"' ||
                ch == '<' || ch == '>' || ch == '|') {
                ch = '_';
            }
        }
        const std::string fileName = std::to_string(idx + 1) + "_" + safeId + ".wav";
        const auto written =
            io::writeWavAtomic(finalDir / fileName, item->pcm, item->sampleRate, format, true);
        const auto verified = io::verifyWavFile(written.finalPath, item->sampleRate,
                                                static_cast<int>(item->pcm.size()),
                                                static_cast<core::Frame>(item->pcm[0].size()));
        if (verified.frames != written.frames) result.allVerified = false;
        result.files.push_back(written);
    }

    result.sidecarJsonPath = finalDir / "kit.json";
    std::ofstream sidecar(result.sidecarJsonPath, std::ios::binary | std::ios::trunc);
    sidecar << "{\n";
    sidecar << "  \"schemaVersion\": " << core::kSchemaVersion << ",\n";
    sidecar << "  \"engineRevision\": " << core::json::quote(core::kEngineRevision) << ",\n";
    sidecar << "  \"sourceFingerprint\": " << core::json::quote(sourceFingerprint) << ",\n";
    sidecar << "  \"parameters\": {\n";
    sidecar << "    \"identity\": " << core::json::number(settings.identity) << ",\n";
    sidecar << "    \"punch\": " << core::json::number(settings.punch) << ",\n";
    sidecar << "    \"decay\": " << core::json::number(settings.decay) << ",\n";
    sidecar << "    \"character\": " << core::json::number(settings.character) << ",\n";
    sidecar << "    \"dirt\": " << core::json::number(settings.dirt) << ",\n";
    sidecar << "    \"materialX\": " << core::json::number(settings.materialX) << ",\n";
    sidecar << "    \"materialY\": " << core::json::number(settings.materialY) << "\n";
    sidecar << "  },\n";
    sidecar << "  \"items\": [\n";
    for (std::size_t i = 0; i < sorted.size(); ++i) {
        const auto* item = sorted[i];
        sidecar << "    {\n";
        sidecar << "      \"candidateId\": " << core::json::quote(item->candidateId) << ",\n";
        sidecar << "      \"assemblyVersion\": "
                << core::json::quote(item->plan.assemblyVersion.empty()
                                         ? std::string(kAssemblySingle)
                                         : item->plan.assemblyVersion)
                << ",\n";
        sidecar << "      \"planId\": " << core::json::quote(item->plan.planId) << ",\n";
        sidecar << "      \"fileName\": "
                << core::json::quote(result.files[i].finalPath.filename().string()) << ",\n";
        sidecar << "      \"attack\": " << (item->attack ? "true" : "false") << ",\n";
        sidecar << "      \"impactFrame\": " << item->impactFrame << ",\n";
        sidecar << "      \"leadFrames\": " << item->leadFrames << ",\n";
        sidecar << "      \"sampleRate\": " << item->sampleRate << ",\n";
        sidecar << "      \"layers\": [";
        bool firstL = true;
        for (const auto& optL : item->plan.layers) {
            if (!optL.has_value()) continue;
            if (!firstL) sidecar << ", ";
            firstL = false;
            sidecar << "{\"layer\": " << core::json::quote(std::string(layerName(optL->layer)))
                    << ", \"candidateId\": " << core::json::quote(optL->candidateId)
                    << ", \"componentKind\": "
                    << core::json::quote(std::string(analysis::componentKindString(optL->componentKind)))
                    << ", \"processingVersion\": " << core::json::quote(optL->processingVersion)
                    << ", \"first\": " << optL->first << ", \"end\": " << optL->end
                    << ", \"sourceFirst\": " << optL->sourceFirst
                    << ", \"sourceEnd\": " << optL->sourceEnd
                    << ", \"offset\": " << optL->offset
                    << ", \"gainDb\": " << core::json::number(optL->gainDb)
                    << ", \"fadeIn\": " << optL->fadeIn
                    << ", \"fadeOut\": " << optL->fadeOut << "}";
        }
        sidecar << "],\n";
        const auto& ir = item->imprintReport;
        sidecar << "      \"imprint\": {\"version\": " << core::json::quote(ir.imprintVersion)
                << ", \"amount\": " << core::json::number(ir.amount)
                << ", \"fingerprint\": " << core::json::quote(ir.imprintFingerprint)
                << ", \"envelopeDonor\": ";
        if (ir.envelopeDonor.has_value()) {
            sidecar << "{\"candidateId\": " << core::json::quote(ir.envelopeDonor->candidateId)
                    << ", \"first\": " << ir.envelopeDonor->first
                    << ", \"end\": " << ir.envelopeDonor->end << "}";
        } else {
            sidecar << "null";
        }
        sidecar << ", \"fillDonor\": ";
        if (ir.fillDonor.has_value()) {
            sidecar << "{\"candidateId\": " << core::json::quote(ir.fillDonor->candidateId)
                    << ", \"first\": " << ir.fillDonor->first
                    << ", \"end\": " << ir.fillDonor->end << "}";
        } else {
            sidecar << "null";
        }
        sidecar << ", \"lowDonor\": ";
        if (ir.lowDonor.has_value()) {
            sidecar << "{\"candidateId\": " << core::json::quote(ir.lowDonor->candidateId)
                    << ", \"first\": " << ir.lowDonor->first
                    << ", \"end\": " << ir.lowDonor->end << "}";
        } else {
            sidecar << "null";
        }
        sidecar << ", \"filledErbBands\": [";
        for (std::size_t bi = 0; bi < ir.filledErbBands.size(); ++bi) {
            sidecar << (bi ? ", " : "") << ir.filledErbBands[bi];
        }
        sidecar << "], \"deficitBefore\": " << core::json::number(ir.deficitBefore)
                << ", \"deficitAfter\": " << core::json::number(ir.deficitAfter)
                << ", \"lowBefore\": " << core::json::number(ir.lowBefore)
                << ", \"lowAfter\": " << core::json::number(ir.lowAfter)
                << ", \"lowFillApplied\": " << (ir.lowFillApplied ? "true" : "false")
                << ", \"omittedReason\": " << core::json::quote(ir.omittedReason)
                << ", \"lowOmittedReason\": " << core::json::quote(ir.lowOmittedReason) << "},\n";
        sidecar << "      \"sha256\": " << core::json::quote(result.files[i].contentSha256) << "\n";
        sidecar << "    }" << (i + 1 < sorted.size() ? "," : "") << "\n";
    }
    sidecar << "  ]\n}\n";
    return result;
}

// ============================================================================
// SOUND-P2: Layered Source Shot Planning & Coherent Single-Hit Assembly
// ============================================================================

namespace {

std::uint64_t p2Splitmix64(std::uint64_t x) noexcept {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

core::Frame engineToSourceAbsFrame(const analysis::SourceIndex& idx, core::Frame engFrame) noexcept {
    const core::Frame clamped = std::clamp<core::Frame>(engFrame, 0, std::max<core::Frame>(0, idx.engineFrames));
    return idx.decodedOrigin + idx.firstSourceFrame +
           core::mapSourceToInternalFrame(clamped, 0, std::max(1, idx.engineHz), std::max(1, idx.sourceHz));
}

core::Frame safeCandidateEndFrame(const analysis::SourceIndex& idx, const analysis::CandidateEntry& c,
                                  core::Frame startFrame, int maxFrames) noexcept {
    const int fs = std::max(1, idx.engineHz);
    core::Frame endF = std::min<core::Frame>(idx.engineFrames, startFrame + std::max(1, maxFrames));
    if (c.sourceFeatures.observedMs > 0.0f) {
        const core::Frame obsEnd =
            c.impactFrame + static_cast<core::Frame>(std::llround(c.sourceFeatures.observedMs * fs / 1000.0));
        if (obsEnd > startFrame) endF = std::min(endF, obsEnd);
    }
    if (idx.baseScan) {
        const core::Frame minNext = c.impactFrame + std::max<core::Frame>(1, fs * 15 / 1000);
        for (int atkBin : idx.baseScan->strongAttackBins) {
            if (atkBin < 0 || atkBin >= static_cast<int>(idx.baseScan->probes.size())) continue;
            const core::Frame af = idx.baseScan->probes[static_cast<std::size_t>(atkBin)].start;
            if (af >= minNext && af > startFrame) {
                endF = std::min(endF, af);
                break;
            }
        }
    }
    return std::max(startFrame, std::min(endF, idx.engineFrames));
}

bool intervalsOverlap(core::Frame a0, core::Frame a1, core::Frame b0, core::Frame b1, int margin) noexcept {
    return std::max(a0 - margin, b0) < std::min(a1 + margin, b1);
}

double layerScore(Layer layer, int roleIndex, const analysis::CandidateEntry& c, bool& eligible) noexcept {
    eligible = false;
    const auto& sf = c.sourceFeatures;
    if (!sf.hasDetailedFeatures) return 0.0;
    const int r = std::clamp(roleIndex, 0, 3);
    const double roleAff = std::clamp(static_cast<double>(sf.affinity[static_cast<std::size_t>(r)]), 0.0, 1.0);
    const double atk = std::clamp(static_cast<double>(sf.evidence[0]), 0.0, 1.0);
    const double sus = std::clamp(static_cast<double>(sf.evidence[1]), 0.0, 1.0);
    const double fric = std::clamp(static_cast<double>(sf.evidence[2]), 0.0, 1.0);
    const double tail = std::clamp(static_cast<double>(sf.evidence[3]), 0.0, 1.0);
    const double trans = std::clamp(static_cast<double>(sf.evidence[4]), 0.0, 1.0);
    const double early = std::clamp(static_cast<double>(sf.earlyRatio), 0.0, 1.0);
    const double flat = std::clamp(static_cast<double>(sf.flatness), 0.0, 1.0);
    const double midHighShare = static_cast<double>(sf.bandShare[2]) + static_cast<double>(sf.bandShare[3]) +
                                static_cast<double>(sf.bandShare[4]) + static_cast<double>(sf.bandShare[5]);

    switch (layer) {
    case Layer::Attack: {
        if (atk < 0.20 || early < 0.15) return 0.0;
        eligible = true;
        return std::clamp(0.60 * atk + 0.25 * early + 0.15 * roleAff, 0.0, 1.0);
    }
    case Layer::Texture: {
        if (midHighShare < 0.20 || (fric < 0.15 && flat < 0.08 && trans < 0.20)) return 0.0;
        if (atk >= 0.78 && fric < 0.35) return 0.0;
        eligible = true;
        return std::clamp(0.50 * fric + 0.25 * flat + 0.25 * trans, 0.0, 1.0);
    }
    case Layer::Tail: {
        bool anyDecay = false;
        for (int b = 0; b < 4; ++b) {
            if (sf.decayValid[static_cast<std::size_t>(b)] && sf.decayMeasured[static_cast<std::size_t>(b)]) {
                anyDecay = true;
            }
        }
        if (sf.observedMs < 55.0f || (tail < 0.18 && sus < 0.35 && !anyDecay)) return 0.0;
        eligible = true;
        return std::clamp(0.60 * tail + 0.25 * sus + 0.15 * roleAff, 0.0, 1.0);
    }
    case Layer::Body:
        eligible = true;
        return roleAff;
    }
    return 0.0;
}

LayerPick makePick(const analysis::SourceIndex& idx, const analysis::CandidateEntry& c, Layer layer,
                   int roleIndex, const AssemblyConfig& cfg) noexcept {
    const int fs = std::max(1, idx.engineHz);
    LayerPick pk;
    pk.layer = layer;
    pk.candidateId = c.id;
    pk.componentKind = c.componentKind;
    pk.processingVersion = c.processingVersion;
    const core::Frame imp = std::clamp<core::Frame>(c.impactFrame, 0, std::max<core::Frame>(0, idx.engineFrames - 1));

    if (layer == Layer::Body) {
        pk.first = imp;
        pk.end = safeCandidateEndFrame(idx, c, imp, fs / 2);
        pk.offset = 0;
        pk.gainDb = 0.0;
        pk.fadeIn = 0;
        pk.fadeOut = std::max(1, fs / 500);
    } else if (layer == Layer::Attack) {
        const int maxLen = std::max(16, static_cast<int>(std::llround(fs * 0.018)));
        pk.first = imp;
        pk.end = safeCandidateEndFrame(idx, c, imp, maxLen);
        pk.offset = 0;
        pk.gainDb = cfg.attackTargetDb;
        pk.fadeIn = 0;
        const int dur = static_cast<int>(pk.end - pk.first);
        pk.fadeOut = std::clamp(static_cast<int>(std::llround(fs * 0.007)), std::max(1, fs * 4 / 1000),
                                std::max(1, std::min(dur, fs * 10 / 1000)));
    } else if (layer == Layer::Texture) {
        const int maxLen = std::max(32, static_cast<int>(std::llround(fs * (roleIndex == 0 ? 0.055 : 0.086))));
        pk.first = imp;
        pk.end = safeCandidateEndFrame(idx, c, imp, maxLen);
        pk.offset = static_cast<int>(std::llround(fs * 0.004));
        pk.gainDb = (roleIndex == 0) ? (cfg.textureTargetDb - 3.0) : cfg.textureTargetDb;
        const int dur = static_cast<int>(pk.end - pk.first);
        pk.fadeIn = std::clamp(static_cast<int>(std::llround(fs * 0.003)), std::max(1, fs * 2 / 1000),
                               std::max(1, dur / 3));
        pk.fadeOut = std::clamp(static_cast<int>(std::llround(fs * 0.014)), std::max(1, fs * 4 / 1000),
                                std::max(1, dur / 2));
    } else {
        const int skipAtk = static_cast<int>(std::llround(fs * 0.022));
        const core::Frame tailStart = std::min(idx.engineFrames, imp + skipAtk);
        const int maxLen = std::max(32, static_cast<int>(std::llround(fs * 0.180)));
        pk.first = tailStart;
        pk.end = safeCandidateEndFrame(idx, c, tailStart, maxLen);
        const double joinMs = (roleIndex == 2) ? 28.0 : ((roleIndex == 0) ? 52.0 : 38.0);
        pk.offset = static_cast<int>(std::llround(fs * joinMs / 1000.0));
        pk.gainDb = cfg.tailTargetDb;
        const int dur = static_cast<int>(pk.end - pk.first);
        pk.fadeIn = std::clamp(static_cast<int>(std::llround(fs * 0.018)), std::max(1, fs * 10 / 1000),
                               std::max(1, dur / 2));
        pk.fadeOut = std::clamp(static_cast<int>(std::llround(fs * 0.020)), std::max(1, fs * 8 / 1000),
                                std::max(1, dur / 2));
    }

    pk.sourceFirst = engineToSourceAbsFrame(idx, pk.first);
    pk.sourceEnd = engineToSourceAbsFrame(idx, pk.end);
    return pk;
}

double computeLowBandEnergy80ms(const drum::Channels& pcm, int fs, int leadFrames) noexcept {
    if (pcm.empty() || pcm[0].empty() || fs <= 0) return 0.0;
    const int n = static_cast<int>(pcm[0].size());
    const int start = std::clamp(leadFrames, 0, n);
    const int end = std::min(n, start + static_cast<int>(std::llround(fs * 0.080)));
    if (end <= start) return 0.0;
    const double alpha = 1.0 - std::exp(-2.0 * pi * 180.0 / static_cast<double>(fs));
    double sqSum = 0.0;
    for (const auto& ch : pcm) {
        double lp = 0.0;
        for (int i = start; i < end; ++i) {
            lp += alpha * (ch[static_cast<std::size_t>(i)] - lp);
            sqSum += lp * lp;
        }
    }
    return sqSum / static_cast<double>(pcm.size() * static_cast<std::size_t>(end - start));
}

void applyHighPass180InPlace(drum::Channels& buf, int fs) noexcept {
    if (buf.empty() || fs <= 0) return;
    const double alpha = 1.0 - std::exp(-2.0 * pi * 180.0 / static_cast<double>(fs));
    for (auto& ch : buf) {
        double lp = 0.0;
        for (double& x : ch) {
            lp += alpha * (x - lp);
            x -= lp;
        }
    }
}

drum::Channels extractLayerSlice(const LayerContributor& contrib, const LayerPick& pick,
                                 int targetChannels, int fs, int outLen, int leadFrames) {
    drum::Channels slice(static_cast<std::size_t>(targetChannels),
                         drum::Signal(static_cast<std::size_t>(outLen), 0.0));
    if (!contrib.parts || contrib.parts->empty() || pick.end <= pick.first) return slice;

    const int partLen = static_cast<int>((*contrib.parts)[0].s.size());
    const int validLimit = std::max(0, partLen - std::max(0, contrib.tailPad));
    const int validStart = std::max(0, contrib.headPad);
    const int srcStart = static_cast<int>(pick.first - contrib.base);
    int srcLen = static_cast<int>(pick.end - pick.first);

    const int dstStart = leadFrames + pick.offset;
    if (dstStart >= outLen || srcLen <= 0) return slice;
    srcLen = std::min(srcLen, outLen - std::max(0, dstStart));
    if (srcLen < 8) return slice;

    auto fillFrom = [&](bool fullFallback) -> double {
        double sq = 0.0;
        int cnt = 0;
        for (auto& ch : slice) std::fill(ch.begin(), ch.end(), 0.0);
        for (int i = 0; i < srcLen; ++i) {
            const int d = dstStart + i;
            if (d < 0 || d >= outLen) continue;
            const int sIdx = srcStart + i;
            if (sIdx < validStart || sIdx >= validLimit) continue;
            for (int c = 0; c < targetChannels; ++c) {
                const auto sc = static_cast<std::size_t>(std::min(c, static_cast<int>(contrib.parts->size()) - 1));
                const auto& pt = (*contrib.parts)[sc];
                const auto u = static_cast<std::size_t>(sIdx);
                double v = 0.0;
                if (fullFallback) {
                    v = pt.s[u] + pt.t[u] + pt.n[u];
                } else if (pick.layer == Layer::Attack) {
                    v = pt.t[u] + 0.25 * pt.n[u];
                } else if (pick.layer == Layer::Texture) {
                    v = pt.n[u];
                } else {
                    v = pt.s[u] + 0.70 * pt.n[u];
                }
                slice[static_cast<std::size_t>(c)][static_cast<std::size_t>(d)] = v;
                sq += v * v;
            }
            ++cnt;
        }
        return (cnt > 0) ? std::sqrt(sq / static_cast<double>(cnt * targetChannels)) : 0.0;
    };

    double rms = fillFrom(false);
    if (rms < 1e-4) {
        rms = fillFrom(true);
    }
    if (rms < 1e-6) {
        for (auto& ch : slice) std::fill(ch.begin(), ch.end(), 0.0);
        return slice;
    }

    int effectiveLen = srcLen;
    if (pick.layer == Layer::Attack) {
        const int guard = static_cast<int>(std::llround(fs * 0.008));
        double firstPeak = 0.0;
        for (int i = 0; i < std::min(srcLen, guard); ++i) {
            const int d = dstStart + i;
            if (d < 0 || d >= outLen) continue;
            for (int c = 0; c < targetChannels; ++c) {
                firstPeak = std::max(firstPeak, std::abs(slice[static_cast<std::size_t>(c)][static_cast<std::size_t>(d)]));
            }
        }
        if (firstPeak > 1e-6 && srcLen > guard + 4) {
            double trough = firstPeak;
            for (int i = guard; i < srcLen; ++i) {
                const int d = dstStart + i;
                if (d < 0 || d >= outLen) break;
                double sampleAbs = 0.0;
                for (int c = 0; c < targetChannels; ++c) {
                    sampleAbs = std::max(sampleAbs, std::abs(slice[static_cast<std::size_t>(c)][static_cast<std::size_t>(d)]));
                }
                trough = std::min(trough, sampleAbs);
                if (trough < firstPeak * 0.30 && sampleAbs > firstPeak * 0.65) {
                    effectiveLen = i;
                    break;
                }
            }
        }
    }

    const int fIn = std::clamp(pick.fadeIn, 0, effectiveLen);
    const int fOut = std::clamp(std::max(pick.fadeOut, std::max(1, fs / 1000)), 0, effectiveLen);
    for (int i = 0; i < srcLen; ++i) {
        const int d = dstStart + i;
        if (d < 0 || d >= outLen) continue;
        double env = 1.0;
        if (i >= effectiveLen) {
            env = 0.0;
        } else {
            if (fIn > 0 && i < fIn) {
                const double u = static_cast<double>(i) / static_cast<double>(fIn);
                env *= 0.5 - 0.5 * std::cos(pi * u);
            }
            const int rem = effectiveLen - 1 - i;
            if (fOut > 0 && rem < fOut) {
                const double u = static_cast<double>(rem) / static_cast<double>(fOut);
                env *= 0.5 - 0.5 * std::cos(pi * u);
            }
        }
        for (int c = 0; c < targetChannels; ++c) {
            slice[static_cast<std::size_t>(c)][static_cast<std::size_t>(d)] *= env;
        }
    }
    return slice;
}

double sliceRmsRange(const drum::Channels& chs, int start, int len) noexcept {
    if (chs.empty() || len <= 0) return 0.0;
    const int n = static_cast<int>(chs[0].size());
    const int lo = std::clamp(start, 0, n);
    const int hi = std::clamp(start + len, lo, n);
    if (hi <= lo) return 0.0;
    double sq = 0.0;
    for (const auto& ch : chs) {
        for (int i = lo; i < hi; ++i) sq += ch[static_cast<std::size_t>(i)] * ch[static_cast<std::size_t>(i)];
    }
    return std::sqrt(sq / static_cast<double>(chs.size() * static_cast<std::size_t>(hi - lo)));
}

} // namespace

double materialXySelectionBonus(const analysis::CandidateEntry& c, double materialX,
                                double materialY) noexcept {
    if (!c.sourceFeatures.hasDetailedFeatures) return 0.0;
    const auto w = core::materialWeights(materialX, materialY);
    if (w[0] >= 1.0 - 1e-9) return 0.0;
    const auto& sf = c.sourceFeatures;
    const double mech = 0.55 * (sf.periodicityValid ? static_cast<double>(sf.periodicity) : 0.35) +
                        0.45 * static_cast<double>(sf.evidence[1]);
    const double digi = 0.45 * static_cast<double>(sf.earlyRatio) +
                        0.30 * static_cast<double>(sf.evidence[0]) +
                        0.25 * static_cast<double>(sf.evidence[4]);
    const double deg = 0.55 * static_cast<double>(sf.evidence[2]) +
                       0.25 * static_cast<double>(sf.flatness) +
                       0.20 * (c.componentKind == analysis::ComponentKind::Residual ? 1.0 : 0.0);
    const double alien = 0.55 * static_cast<double>(sf.evidence[4]) +
                         0.25 * static_cast<double>(sf.evidence[3]) +
                         0.20 * static_cast<double>(sf.flatness);
    const double raw = w[1] * mech + w[2] * digi + w[3] * deg + w[4] * alien;
    return std::clamp(0.10 * raw, 0.0, 0.10);
}

std::string computePlanId(const std::string& sourceFingerprint, core::Frame firstSourceFrame,
                          core::Frame endSourceFrame, int engineHz, const ShotPlan& plan) {
    std::ostringstream os;
    os << sourceFingerprint << "|" << firstSourceFrame << ":" << endSourceFrame << "|" << engineHz
       << "|" << plan.roleIndex << "|"
       << (plan.assemblyVersion.empty() ? std::string(kAssemblyLayers) : plan.assemblyVersion);
    for (int i = 0; i < 4; ++i) {
        os << "|L" << i << ":";
        if (plan.layers[static_cast<std::size_t>(i)].has_value()) {
            const auto& p = *plan.layers[static_cast<std::size_t>(i)];
            os << p.candidateId << "," << p.first << ":" << p.end << "," << p.offset << ","
               << static_cast<std::int64_t>(std::llround(p.gainDb * 1000.0)) << ","
               << p.fadeIn << "," << p.fadeOut;
            if (p.componentKind != analysis::ComponentKind::Raw || !p.processingVersion.empty()) {
                os << "," << analysis::componentKindString(p.componentKind) << ":"
                   << p.processingVersion;
            }
        } else {
            os << "none";
        }
    }
    return "pln-" + core::Sha256::hashString(os.str()).substr(0, 12);
}

ShotPlanCandidates planShot(const analysis::SourceIndex& idx, const analysis::CandidateEntry& body,
                            int roleIndex, std::uint64_t kitSeed, std::uint64_t surfaceRevision,
                            bool replaceSurface, const ShotPlan* previousPlan,
                            const AssemblyConfig& cfg,
                            const MacroSettings* selectionXyBias) {
    ShotPlanCandidates result;
    const int role = std::clamp(roleIndex, 0, 3);
    const int fs = std::max(1, idx.engineHz);
    const int overlapMargin = std::max(1, fs * 25 / 1000);

    const bool keepAttackLocked = (previousPlan && previousPlan->attackLocked);
    auto& plan = result.plan;
    plan.bodyId = body.id;
    plan.assemblyVersion = std::string(kAssemblyLayers);
    plan.roleIndex = role;
    plan.surfaceRevision = surfaceRevision;
    plan.bodyLocked = previousPlan ? (previousPlan->bodyLocked || previousPlan->attackLocked) : false;
    plan.attackLocked = keepAttackLocked;
    plan.layers[0] = (previousPlan && previousPlan->layers[0].has_value() && previousPlan->bodyId == body.id)
                         ? previousPlan->layers[0]
                         : makePick(idx, body, Layer::Body, role, cfg);
    if (keepAttackLocked) {
        // SOUND-P5.5 C2: preserve Attack layer verbatim (or none if absent — never invent an Attack!).
        plan.layers[1] = previousPlan->layers[1];
    }

    if (!body.sourceFeatures.hasDetailedFeatures || idx.candidates.size() <= 1) {
        plan.planId = computePlanId(idx.contentFingerprint, idx.firstSourceFrame, idx.endSourceFrame,
                                    idx.engineHz, plan);
        return result;
    }

    const auto& bodyPick = *plan.layers[0];
    const double gainMargin = replaceSurface ? 0.0 : cfg.minGainOverBody;

    struct RankedCand {
        std::size_t idxPos = 0;
        double score = 0.0;
        LayerPick pick;
    };
    std::array<std::vector<RankedCand>, 4> rankedPerLayer;

    for (int l = 1; l <= 3; ++l) {
        const Layer layer = static_cast<Layer>(l);
        if (keepAttackLocked && layer == Layer::Attack) continue;
        if (role == 3 && layer == Layer::Attack && !replaceSurface) continue;

        bool bodyElig = false;
        const double bodyLayerScore = layerScore(layer, role, body, bodyElig);
        if (!replaceSurface && bodyElig && bodyLayerScore >= 0.72) continue;

        const double minScore = replaceSurface ? (cfg.minLayerScore * 0.72) : cfg.minLayerScore;

        for (std::size_t ci = 0; ci < idx.candidates.size(); ++ci) {
            const auto& c = idx.candidates[ci];
            if (c.id == body.id) continue;
            if (!c.sourceFeatures.hasDetailedFeatures) continue;
            bool elig = false;
            double sc = layerScore(layer, role, c, elig);
            if (!elig || sc < minScore) continue;
            if (sc < bodyLayerScore + gainMargin) continue;
            // SOUND-P5.5 B2: prefer residual material for Texture/Tail & Hat surface layers.
            if (c.componentKind == analysis::ComponentKind::Residual &&
                (layer == Layer::Texture || layer == Layer::Tail || role == 2)) {
                sc = std::min(1.0, sc + 0.08);
            }
            // SOUND-P5.5 C2: optional Material XY bias ONLY during explicit replace (capped <= 0.10).
            if (selectionXyBias) {
                sc = std::min(1.0, sc + materialXySelectionBonus(c, selectionXyBias->materialX,
                                                                 selectionXyBias->materialY));
            }

            LayerPick pk = makePick(idx, c, layer, role, cfg);
            if (pk.end - pk.first < std::max(16, fs * 6 / 1000)) continue;
            // Residual extracted from same region is still disallowed as self-Body replacement,
            // and for auxiliary layers keep standard overlap separation from Body unless distinct residual.
            const bool isSameParentResidual =
                (c.componentKind == analysis::ComponentKind::Residual && c.parentCandidateId == body.id);
            if (!isSameParentResidual &&
                intervalsOverlap(pk.first, pk.end, bodyPick.first, bodyPick.end, overlapMargin)) {
                continue;
            }
            rankedPerLayer[static_cast<std::size_t>(l)].push_back({ci, sc, std::move(pk)});
        }

        auto& vec = rankedPerLayer[static_cast<std::size_t>(l)];
        std::sort(vec.begin(), vec.end(), [](const RankedCand& a, const RankedCand& b) {
            const auto qa = static_cast<std::int64_t>(std::llround(a.score * 1e6));
            const auto qb = static_cast<std::int64_t>(std::llround(b.score * 1e6));
            if (qa != qb) return qa > qb;
            return a.pick.candidateId < b.pick.candidateId;
        });
    }

    auto compatible = [&](const std::optional<LayerPick>& a, const std::optional<LayerPick>& b) {
        if (!a.has_value() || !b.has_value()) return true;
        if (a->candidateId == b->candidateId) return false;
        return !intervalsOverlap(a->first, a->end, b->first, b->end, overlapMargin);
    };

    if (!replaceSurface) {
        for (int l : {1, 2, 3}) {
            if (keepAttackLocked && l == 1) continue;
            const auto& vec = rankedPerLayer[static_cast<std::size_t>(l)];
            for (const auto& rc : vec) {
                bool ok = true;
                for (int prev = 1; prev < l; ++prev) {
                    if (!compatible(rc.pick, plan.layers[static_cast<std::size_t>(prev)])) {
                        ok = false;
                        break;
                    }
                }
                if (!ok) continue;
                if (!plan.layers[static_cast<std::size_t>(l)].has_value()) {
                    plan.layers[static_cast<std::size_t>(l)] = rc.pick;
                } else if (!result.fallbacks[static_cast<std::size_t>(l)].has_value()) {
                    result.fallbacks[static_cast<std::size_t>(l)] = rc.pick;
                    break;
                }
            }
        }
    } else {
        auto prevSig = [&]() -> std::string {
            if (!previousPlan) return {};
            std::string s;
            for (int l = 1; l <= 3; ++l) {
                s += "|";
                if (previousPlan->layers[static_cast<std::size_t>(l)].has_value()) {
                    s += previousPlan->layers[static_cast<std::size_t>(l)]->candidateId;
                }
            }
            return s;
        }();

        struct Combo {
            std::array<std::optional<LayerPick>, 4> layers;
            double totalScore = 0.0;
            std::string sig;
        };
        std::vector<Combo> combos;

        auto topList = [&](int l) {
            std::vector<std::optional<RankedCand>> opts;
            const auto& vec = rankedPerLayer[static_cast<std::size_t>(l)];
            const std::size_t cap = std::min<std::size_t>(vec.size(), 4);
            for (std::size_t i = 0; i < cap; ++i) opts.push_back(vec[i]);
            opts.push_back(std::nullopt);
            return opts;
        };

        std::vector<std::optional<RankedCand>> aOpts;
        if (keepAttackLocked) {
            if (plan.layers[1].has_value()) {
                aOpts.push_back(RankedCand{0, 0.5, *plan.layers[1]});
            } else {
                aOpts.push_back(std::nullopt);
            }
        } else {
            aOpts = topList(1);
        }
        const auto tOpts = topList(2);
        const auto rOpts = topList(3);

        for (const auto& ao : aOpts) {
            const std::optional<LayerPick> ap = ao ? std::optional<LayerPick>(ao->pick) : std::nullopt;
            for (const auto& to : tOpts) {
                const std::optional<LayerPick> tp = to ? std::optional<LayerPick>(to->pick) : std::nullopt;
                if (!compatible(ap, tp)) continue;
                for (const auto& ro : rOpts) {
                    const std::optional<LayerPick> rp = ro ? std::optional<LayerPick>(ro->pick) : std::nullopt;
                    if (!compatible(ap, rp) || !compatible(tp, rp)) continue;
                    if (!ap && !tp && !rp) continue;
                    std::string sig = "|" + (ap ? ap->candidateId : std::string{}) +
                                      "|" + (tp ? tp->candidateId : std::string{}) +
                                      "|" + (rp ? rp->candidateId : std::string{});
                    if (sig == prevSig) continue;
                    Combo cb;
                    cb.layers[0] = plan.layers[0];
                    cb.layers[1] = ap;
                    cb.layers[2] = tp;
                    cb.layers[3] = rp;
                    cb.totalScore = (ao ? ao->score : 0.0) + (to ? to->score : 0.0) + (ro ? ro->score : 0.0);
                    cb.sig = std::move(sig);
                    combos.push_back(std::move(cb));
                }
            }
        }

        if (!combos.empty()) {
            std::sort(combos.begin(), combos.end(), [](const Combo& a, const Combo& b) {
                const auto qa = static_cast<std::int64_t>(std::llround(a.totalScore * 1e6));
                const auto qb = static_cast<std::int64_t>(std::llround(b.totalScore * 1e6));
                if (qa != qb) return qa > qb;
                return a.sig < b.sig;
            });
            const std::size_t topPool = std::min<std::size_t>(combos.size(), 8);
            const std::uint64_t h = p2Splitmix64(
                kitSeed ^ p2Splitmix64(surfaceRevision * 67ULL + static_cast<std::uint64_t>(role) * 29ULL));
            const auto& chosen = combos[static_cast<std::size_t>(h % topPool)];
            plan.layers = chosen.layers;
        } else if (previousPlan && previousPlan->bodyId == body.id) {
            plan = *previousPlan;
        }
    }

    plan.planId = computePlanId(idx.contentFingerprint, idx.firstSourceFrame, idx.endSourceFrame,
                                idx.engineHz, plan);
    return result;
}

PreparedShot assembleShot(const PreparedShot& bodyShot, const ShotPlan& requestedPlan,
                          std::span<const LayerContributor> contributors,
                          const std::array<std::optional<LayerPick>, 4>& fallbacks,
                          const AssemblyConfig& cfg,
                          std::atomic<size_t>* measurementCalls) {
    PreparedShot out = bodyShot;
    out.plan = requestedPlan;

    if (bodyShot.pcm.empty() || bodyShot.pcm[0].empty() || bodyShot.peak <= 1e-8 ||
        bodyShot.activeRms <= 1e-8 || !requestedPlan.hasAuxiliaryLayers()) {
        return out;
    }

    const int fs = bodyShot.sampleRate;
    const int chs = static_cast<int>(bodyShot.pcm.size());
    const int outLen = static_cast<int>(bodyShot.pcm[0].size());
    const int lead = bodyShot.leadFrames;

    auto findContrib = [&](const std::string& cid) -> const LayerContributor* {
        for (const auto& c : contributors) {
            if (c.candidateId == cid && c.parts && !c.parts->empty()) return &c;
        }
        return nullptr;
    };

    const double bodyLowBefore = computeLowBandEnergy80ms(bodyShot.pcm, fs, lead);
    const double maxAuxBoostLin = std::pow(10.0, cfg.maxAuxBoostDb / 20.0);
    const double lowCancelRatio = std::pow(10.0, -cfg.maxLowCancelDb / 10.0);

    drum::Channels mix = bodyShot.pcm;
    bool anyAuxApplied = false;

    for (int l = 1; l <= 3; ++l) {
        const auto& reqOpt = requestedPlan.layers[static_cast<std::size_t>(l)];
        if (!reqOpt.has_value()) continue;

        std::array<const LayerPick*, 2> tries{
            &(*reqOpt),
            fallbacks[static_cast<std::size_t>(l)].has_value()
                ? &(*fallbacks[static_cast<std::size_t>(l)])
                : nullptr};

        bool layerAccepted = false;
        bool hiddenByDecay = false;

        for (const LayerPick* pkPtr : tries) {
            if (!pkPtr) continue;
            LayerPick pk = *pkPtr;

            if (pk.layer == Layer::Tail && (lead + pk.offset + std::max(16, fs * 15 / 1000) >= outLen)) {
                hiddenByDecay = true;
                break;
            }

            const auto* contrib = findContrib(pk.candidateId);
            if (!contrib) continue;

            drum::Channels aux = extractLayerSlice(*contrib, pk, chs, fs, outLen, lead);
            if (requestedPlan.roleIndex == 0 && (pk.layer == Layer::Texture || pk.layer == Layer::Tail)) {
                applyHighPass180InPlace(aux, fs);
            }

            const int segLen = std::min(outLen - std::max(0, lead + pk.offset),
                                        static_cast<int>(pk.end - pk.first));
            const double auxRms = sliceRmsRange(aux, lead + pk.offset, segLen);
            if (!std::isfinite(auxRms) || auxRms < 1e-5) continue;

            const double bodyRefRms = std::max(1e-5, bodyShot.activeRms);
            const double targetLin = std::pow(10.0, pk.gainDb / 20.0);
            const double rawScale = (bodyRefRms * targetLin) / auxRms;
            const double scale = std::clamp(rawScale, 0.0, maxAuxBoostLin);

            if (auxRms * scale < 1e-5) continue;

            auto buildCandidateMix = [&](const drum::Channels& layerBuf) {
                drum::Channels cand = mix;
                if (pk.layer == Layer::Attack) {
                    const int xfade = std::clamp(pk.fadeOut, std::max(1, fs * 4 / 1000),
                                                 std::min(outLen - lead, fs * 12 / 1000));
                    const double alpha180 = 1.0 - std::exp(-2.0 * pi * 180.0 / static_cast<double>(fs));
                    for (int c = 0; c < chs; ++c) {
                        double lpBody = 0.0;
                        double lpAux = 0.0;
                        for (int i = 0; i < outLen; ++i) {
                            const double bVal = cand[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)];
                            const double aVal = layerBuf[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] * scale;
                            lpBody += alpha180 * (bVal - lpBody);
                            lpAux += alpha180 * (aVal - lpAux);
                            const double bHi = bVal - lpBody;
                            const double aHi = aVal - lpAux;
                            const int rel = i - lead;
                            if (rel >= 0 && rel < xfade) {
                                const double u = static_cast<double>(rel) / static_cast<double>(xfade);
                                const double w = 0.5 - 0.5 * std::cos(pi * u);
                                cand[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] =
                                    lpBody + (1.0 - w) * aHi + (0.35 + 0.65 * w) * bHi +
                                    (requestedPlan.roleIndex == 0 ? 0.0 : 0.25 * (1.0 - w) * lpAux);
                            } else if (rel >= xfade && rel < static_cast<int>(pk.end - pk.first)) {
                                cand[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] = bVal + 0.25 * aHi;
                            }
                        }
                    }
                } else {
                    for (int c = 0; c < chs; ++c) {
                        for (int i = 0; i < outLen; ++i) {
                            cand[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] +=
                                layerBuf[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] * scale;
                        }
                    }
                }
                return cand;
            };

            drum::Channels trial = buildCandidateMix(aux);

            if (bodyLowBefore > 1e-8) {
                const double lowAfter = computeLowBandEnergy80ms(trial, fs, lead);
                if (lowAfter < bodyLowBefore * lowCancelRatio) {
                    applyHighPass180InPlace(aux, fs);
                    trial = buildCandidateMix(aux);
                    const double lowRetry = computeLowBandEnergy80ms(trial, fs, lead);
                    if (lowRetry < bodyLowBefore * lowCancelRatio) {
                        continue;
                    }
                }
            }

            const double trialRms = activeRms100ms(trial, fs);
            if (!std::isfinite(trialRms) || trialRms < bodyShot.activeRms * 0.45) {
                continue;
            }

            mix = std::move(trial);
            out.plan.layers[static_cast<std::size_t>(l)] = pk;
            anyAuxApplied = true;
            layerAccepted = true;
            break;
        }

        if (!layerAccepted && !hiddenByDecay) {
            out.plan.layers[static_cast<std::size_t>(l)] = std::nullopt;
        }
    }

    if (!anyAuxApplied) {
        return out;
    }

    applyStereoPeakCap(mix, 0.95);
    out.pcm = std::move(mix);
    out.lengthFrames = static_cast<int>(out.pcm[0].size());
    out.activeRms = activeRms100ms(out.pcm, fs);
    out.peak = bufferPeak(out.pcm);
    if (measurementCalls) ++*measurementCalls;
    out.renderedFeatures = analysis::measureEvent(out.pcm, fs, lead, std::max(1, out.lengthFrames - lead));
    return out;
}

drum::Channels renderLayerAudition(const PreparedShot& bodyShot, const ShotPlan& plan,
                                   std::span<const LayerContributor> contributors,
                                   std::optional<Layer> onlyLayer,
                                   const AssemblyConfig& cfg) {
    if (!onlyLayer.has_value()) {
        return assembleShot(bodyShot, plan, contributors, {}, cfg, nullptr).pcm;
    }
    if (*onlyLayer == Layer::Body) {
        return bodyShot.pcm;
    }
    const int fs = bodyShot.sampleRate;
    const int chs = static_cast<int>(bodyShot.pcm.size());
    const int outLen = bodyShot.pcm.empty() ? 0 : static_cast<int>(bodyShot.pcm[0].size());
    const int lead = bodyShot.leadFrames;
    drum::Channels empty(static_cast<std::size_t>(std::max(1, chs)),
                         drum::Signal(static_cast<std::size_t>(std::max(1, outLen)), 0.0));

    const int lIdx = static_cast<int>(*onlyLayer);
    if (lIdx < 1 || lIdx > 3 || !plan.layers[static_cast<std::size_t>(lIdx)].has_value() ||
        outLen <= 0 || bodyShot.activeRms <= 1e-8) {
        return empty;
    }
    const auto& pk = *plan.layers[static_cast<std::size_t>(lIdx)];
    const LayerContributor* contrib = nullptr;
    for (const auto& c : contributors) {
        if (c.candidateId == pk.candidateId && c.parts && !c.parts->empty()) {
            contrib = &c;
            break;
        }
    }
    if (!contrib) return empty;

    drum::Channels aux = extractLayerSlice(*contrib, pk, chs, fs, outLen, lead);
    if (plan.roleIndex == 0 && (pk.layer == Layer::Texture || pk.layer == Layer::Tail)) {
        applyHighPass180InPlace(aux, fs);
    }
    const int segLen = std::min(outLen - std::max(0, lead + pk.offset),
                                static_cast<int>(pk.end - pk.first));
    const double auxRms = sliceRmsRange(aux, lead + pk.offset, segLen);
    if (auxRms < 1e-6) return empty;

    const double maxAuxBoostLin = std::pow(10.0, cfg.maxAuxBoostDb / 20.0);
    const double targetLin = std::pow(10.0, pk.gainDb / 20.0);
    const double scale = std::clamp((bodyShot.activeRms * targetLin) / auxRms, 0.0, maxAuxBoostLin);
    for (auto& ch : aux) {
        for (double& v : ch) v *= scale;
    }
    applyStereoPeakCap(aux, 0.95);
    return aux;
}

drum::Channels shapeHitByVelocity(const drum::Channels& pcm, int fs, int leadFrames, int roleIndex,
                                  double velocity, double variety) {
    if (pcm.empty() || pcm[0].empty() || fs <= 0 || variety <= 1e-9 || velocity <= 0.0) {
        return pcm; // exact bypass for variety==0 or velocity==0 (SOUND-P4 §4)
    }
    const double tone = std::clamp(hitTone(velocity, variety), -1.0, 1.0);
    if (std::abs(tone) <= 1e-6) {
        return pcm;
    }

    const int chs = static_cast<int>(pcm.size());
    const int n = static_cast<int>(pcm[0].size());
    const int lead = std::clamp(leadFrames, 0, n);

    // Exact complementary 3-band split: low=LP180(x), mid=LP3500(x)-low, high=x-LP3500(x)
    const double a180 = 1.0 - std::exp(-2.0 * pi * 180.0 / static_cast<double>(fs));
    const double a3500 = 1.0 - std::exp(-2.0 * pi * 3500.0 / static_cast<double>(fs));

    // Role sensitivity: Hat/Texture get broader friction response; Kick preserves low end fixed!
    const double fricRoleScale = (roleIndex == 2 || roleIndex == 3) ? 1.20 : ((roleIndex == 0) ? 0.85 : 1.0);
    const double atkDb = (tone < 0.0) ? (tone * 2.5) : (tone * 1.5);          // -2.5 .. +1.5 dB
    const double fricDb = ((tone < 0.0) ? (tone * 4.0) : (tone * 2.0)) * fricRoleScale; // ~ -4 .. +2 dB

    const int atkEnd = static_cast<int>(std::llround(fs * 0.012));   // 12ms
    const int atkFade = static_cast<int>(std::llround(fs * 0.008));  // smooth 12..20ms release
    const int tailStart = static_cast<int>(std::llround(fs * 0.025)); // 25ms soft high-decay point

    drum::Channels out = pcm;
    for (int c = 0; c < chs; ++c) {
        double lp180 = 0.0;
        double lp3500 = 0.0;
        const auto& src = pcm[static_cast<std::size_t>(c)];
        auto& dst = out[static_cast<std::size_t>(c)];

        for (int i = 0; i < n; ++i) {
            const double x = src[static_cast<std::size_t>(i)];
            lp180 += a180 * (x - lp180);
            lp3500 += a3500 * (x - lp3500);
            const double low = lp180;
            const double mid = lp3500 - lp180;
            const double high = x - lp3500;

            const int rel = i - lead;
            if (rel < 0) {
                dst[static_cast<std::size_t>(i)] = x; // preserve pre-roll untouched!
                continue;
            }

            double atkWeight = 0.0;
            if (rel < atkEnd) {
                atkWeight = 1.0;
            } else if (rel < atkEnd + atkFade && atkFade > 0) {
                const double u = static_cast<double>(rel - atkEnd) / static_cast<double>(atkFade);
                atkWeight = 0.5 + 0.5 * std::cos(pi * u);
            }

            // Total mid-high attack gain & high friction gain (clamped total high to -5..+3 dB!)
            const double midGainDb = atkDb * atkWeight * 0.65;
            double hiGainDb = std::clamp(fricDb + atkDb * atkWeight, -5.0, 3.0);

            // Soft hits (tone < 0) gently close high tail earlier after 25ms
            double softHiDecay = 1.0;
            if (tone < 0.0 && rel > tailStart) {
                const double sec = static_cast<double>(rel - tailStart) / static_cast<double>(fs);
                const double tau = 0.025 + (1.0 + tone) * 0.14; // shorter tau for softer hit
                softHiDecay = std::clamp(std::exp(-sec / tau), 0.25, 1.0);
            }

            // Kick low end strictly fixed; non-kick gets at most subtle +-0.6 dB low warmth
            const double lowGain = (roleIndex == 0) ? 1.0 : std::pow(10.0, (tone * 0.4) / 20.0);
            const double midGain = std::pow(10.0, midGainDb / 20.0);
            const double hiGain = std::pow(10.0, hiGainDb / 20.0) * softHiDecay;

            dst[static_cast<std::size_t>(i)] = low * lowGain + mid * midGain + high * hiGain;
        }
    }
    return out;
}

} // namespace d2::rendering
