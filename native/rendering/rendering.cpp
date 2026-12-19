#include "rendering.hpp"
#include "json.hpp"
#include "sha256.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <fstream>
#include <iomanip>
#include <limits>
#include <numbers>
#include <sstream>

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

// Apply 4-band energy/decay/temporal-envelope shaping strictly to a SOURCE buffer (RS-03, FIX-04).
drum::Channels shapeByTargetEvent(const drum::Channels& src, int fs, int lead,
                                  const analysis::TargetEvent& ev, double fidelity) {
    const int len = static_cast<int>(src[0].size());
    drum::Channels out(src.size(), drum::Signal(static_cast<std::size_t>(len), 0.0));
    constexpr double fc[3] = {180.0, 800.0, 3500.0};
    static const double kLn10 = std::log(10.0); // FIX-04: power(-20dB)=0.01 => amp=exp(-t/tau), tau=T20/ln(10)

    for (std::size_t c = 0; c < src.size(); ++c) {
        OnePoleLP lp[3];
        for (int b = 0; b < 3; ++b) lp[b].setCutoff(fc[b], fs);
        for (int i = 0; i < len; ++i) {
            const double x = src[c][static_cast<std::size_t>(i)];
            const double l0 = lp[0].process(x);
            const double l1 = lp[1].process(x);
            const double l2 = lp[2].process(x);
            const std::array<double, 4> bands = {l0, l1 - l0, l2 - l1, x - l2};
            const double tMs =
                (static_cast<double>(std::max(0, i - lead)) * 1000.0) / static_cast<double>(fs);
            double acc = 0.0;
            for (int b = 0; b < 4; ++b) {
                const auto ub = static_cast<std::size_t>(b);
                const double t20Ms = std::max(8.0, ev.bandDecayMs[ub]);
                const double tauMs = std::max(4.0, t20Ms / kLn10);
                double envShape = std::exp(-tMs / tauMs);

                // RES-03: blend with measured per-frame band envelope trajectory when available.
                if (!ev.bandEnvNorm.empty() && ev.envHopMs > 0.0) {
                    const double pos = tMs / ev.envHopMs;
                    const std::size_t idx0 = static_cast<std::size_t>(std::max(0.0, std::floor(pos)));
                    const double frac = pos - static_cast<double>(idx0);
                    double traj = 0.0;
                    if (idx0 + 1 < ev.bandEnvNorm.size()) {
                        traj = (1.0 - frac) * ev.bandEnvNorm[idx0][ub] +
                               frac * ev.bandEnvNorm[idx0 + 1][ub];
                    } else if (idx0 < ev.bandEnvNorm.size()) {
                        traj = ev.bandEnvNorm[idx0][ub];
                    } else {
                        traj = envShape;
                    }
                    envShape = 0.45 * envShape + 0.55 * traj;
                }

                const double bandGain = std::clamp(std::sqrt(ev.bandEnergy[ub] * 4.0), 0.08, 2.2);
                const double shapedGain = (1.0 - fidelity) * 1.0 + fidelity * (bandGain * envShape);
                acc += bands[ub] * shapedGain;
            }
            out[c][static_cast<std::size_t>(i)] = acc * ev.strength;
        }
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

PreparedShot prepareShot(const std::string& candidateId, const std::string& sourceFingerprint,
                         bool attack, const analysis::CandidateWindow& w,
                         const std::vector<drum::Parts>& parts, int fs,
                         const MacroSettings& settings, const analysis::TimbreFeatures& timbre,
                         int lengthFrames) {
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

ResynthResult renderResynth(const analysis::TargetAnalysis& target,
                            std::span<const SourceMaterial> sourcePool, int fs, double fidelity,
                            const MacroSettings& settings, core::CancelToken* cancel) {
    validateMacro(settings);
    fidelity = validateFidelity(fidelity); // FIX-03: strict [0, 1]

    ResynthResult res;
    const int channels = std::clamp(target.channels, 1, 2);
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

    const int defaultShotLen = shotLengthForDecay(fs, settings.decay);
    const int lead = fs / 500;

    // FIX-02: consume shared PreparedShot / renderMaterial including MATERIAL XY, CHARACTER, DIRT.
    struct RenderedShot {
        const SourceMaterial* item = nullptr;
        drum::Channels pcm;
        int leadFrames = 0;
        double activeRms = 0.0;
        double peak = 0.0;
    };
    std::vector<RenderedShot> rawShots;
    rawShots.reserve(usable.size());
    double maxShotRms = 0.0;
    for (const auto* item : usable) {
        drum::Channels shot;
        int shotLead = lead;
        double shotRms = 0.0;
        double shotPeak = 0.0;
        if (item->prepared && item->prepared->sampleRate == fs &&
            item->prepared->settingsHash == settings.hash() && !item->prepared->pcm.empty()) {
            shot = item->prepared->pcm;
            shotLead = item->prepared->leadFrames;
            shotRms = item->prepared->activeRms;
            shotPeak = item->prepared->peak;
        } else {
            analysis::CandidateWindow w;
            w.hit = item->localHit;
            const int maxAvail = static_cast<int>(item->parts[0].s.size()) - item->localHit + lead;
            const int renderLen = std::max(lead + fs / 500 + 1, std::min(defaultShotLen, maxAvail));
            shot = renderMaterial(w, item->parts, fs, settings, renderLen);
            shotRms = activeRms100ms(shot, fs);
            shotPeak = bufferPeak(shot);
        }
        maxShotRms = std::max(maxShotRms, shotRms);
        rawShots.push_back({item, std::move(shot), shotLead, shotRms, shotPeak});
    }

    constexpr double kMinAbsRms = 1e-4;
    constexpr double kMinRelRms = 0.03;
    constexpr double kNominalShotRms = 0.10;
    constexpr double kMaxShotPeak = 0.85;

    const double shotFloor = std::max(kMinAbsRms, maxShotRms * kMinRelRms);
    std::vector<RenderedShot> baseShots;
    baseShots.reserve(rawShots.size());
    for (auto& s : rawShots) {
        if (s.activeRms < shotFloor || s.peak <= 1e-9) continue;
        const double gain = std::min(kNominalShotRms / s.activeRms, kMaxShotPeak / s.peak);
        for (auto& ch : s.pcm) {
            for (double& v : ch) v *= gain;
        }
        s.activeRms *= gain;
        s.peak *= gain;
        baseShots.push_back(std::move(s));
    }
    if (baseShots.empty()) {
        res.ok = false;
        res.status = core::ErrorCode::Silent;
        res.reason = "All SOURCE candidates fell below usable energy floor; no synthetic fallback";
        return res;
    }

    for (const auto& ev : target.events) {
        if (cancel) cancel->throwIfCancelled();
        const core::Frame anchorFrame = scaleFrame(ev.onsetFrame);
        if (anchorFrame < 0 || anchorFrame >= totalFrames) continue;

        std::size_t bestIdx = 0;
        double bestErr = std::numeric_limits<double>::infinity();
        for (std::size_t i = 0; i < baseShots.size(); ++i) {
            double err = 0.0;
            for (int b = 0; b < 4; ++b) {
                const double d =
                    ev.bandEnergy[static_cast<std::size_t>(b)] -
                    baseShots[i].item->timbre.bandEnergy[static_cast<std::size_t>(b)];
                err += d * d;
            }
            if (err < bestErr) {
                bestErr = err;
                bestIdx = i;
            }
        }

        const auto& chosen = baseShots[bestIdx];
        const auto shaped = shapeByTargetEvent(chosen.pcm, fs, chosen.leadFrames, ev, fidelity);
        const int copyLen = static_cast<int>(shaped[0].size());

        // FIX-01: align impact (index == chosen.leadFrames) EXACTLY onto anchorFrame (lag = 0).
        const core::Frame rawStart = anchorFrame - chosen.leadFrames;
        const int srcOffset = (rawStart < 0) ? static_cast<int>(-rawStart) : 0;
        const core::Frame dstStart = (rawStart < 0) ? 0 : rawStart;

        for (int i = srcOffset; i < copyLen; ++i) {
            const core::Frame dstIdx = dstStart + (i - srcOffset);
            if (dstIdx >= totalFrames) break;
            for (int c = 0; c < channels; ++c) {
                const std::size_t srcCh =
                    static_cast<std::size_t>(std::min(c, static_cast<int>(shaped.size()) - 1));
                res.pcm[static_cast<std::size_t>(c)][static_cast<std::size_t>(dstIdx)] +=
                    shaped[srcCh][static_cast<std::size_t>(i)];
            }
        }

        res.placements.push_back({ev.onsetFrame, anchorFrame, chosen.item->candidateId, bestErr,
                                  ev.strength, ev.bandDecayMs, ev.bandDecayMeasured});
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
        sidecar << "      \"fileName\": "
                << core::json::quote(result.files[i].finalPath.filename().string()) << ",\n";
        sidecar << "      \"attack\": " << (item->attack ? "true" : "false") << ",\n";
        sidecar << "      \"impactFrame\": " << item->impactFrame << ",\n";
        sidecar << "      \"leadFrames\": " << item->leadFrames << ",\n";
        sidecar << "      \"sampleRate\": " << item->sampleRate << ",\n";
        sidecar << "      \"sha256\": " << core::json::quote(result.files[i].contentSha256) << "\n";
        sidecar << "    }" << (i + 1 < sorted.size() ? "," : "") << "\n";
    }
    sidecar << "  ]\n}\n";
    return result;
}

} // namespace d2::rendering
