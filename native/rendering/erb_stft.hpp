#pragma once

#include "core.hpp"
#include "wav.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <numbers>
#include <vector>

namespace d2::rendering::detail {

inline constexpr double kPi = std::numbers::pi;
inline constexpr int kStftSize = 1024;
inline constexpr int kStftHop = 256;
inline constexpr int kStftBins = kStftSize / 2 + 1;
inline constexpr int kErbBands = 32;
using Complex = std::complex<double>;

inline void fftRadix2(std::vector<Complex>& a, bool inverse) {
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
        const Complex step = std::polar(1.0, (inverse ? 2.0 : -2.0) * kPi / static_cast<double>(width));
        for (int k = 0; k < n; k += width) {
            Complex w = 1.0;
            for (int i = k; i < k + width / 2; ++i) {
                const Complex x = a[i];
                const Complex y = w * a[i + width / 2];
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

inline double erbToHz(double e) noexcept {
    return (std::pow(10.0, e / 21.4) - 1.0) / 0.00437;
}

inline const std::array<double, kStftSize>& sqrtHann1024() noexcept {
    static const auto win = [] {
        std::array<double, kStftSize> w{};
        for (int i = 0; i < kStftSize; ++i) {
            const double h =
                0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(kStftSize));
            w[static_cast<std::size_t>(i)] = std::sqrt(std::max(0.0, h));
        }
        return w;
    }();
    return win;
}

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
    std::array<double, kErbBands> bandCenterHz{};
};

inline ErbMap buildErbMap(int fs) {
    ErbMap m;
    m.fs = fs;
    const double fLo = 180.0;
    const double fHi = std::min(16000.0, 0.495 * static_cast<double>(fs));
    const double eLo = hzToErb(fLo);
    const double eHi = hzToErb(fHi);
    const double eSpan = std::max(1e-6, eHi - eLo);

    for (int b = 0; b < kErbBands; ++b) {
        const double e = eLo + eSpan * (static_cast<double>(b) / static_cast<double>(kErbBands - 1));
        m.bandCenterHz[static_cast<std::size_t>(b)] = erbToHz(e);
    }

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

inline const ErbMap& cachedErbMap(int fs) {
    static const ErbMap m44 = buildErbMap(44100);
    static const ErbMap m48 = buildErbMap(48000);
    if (fs == 44100) return m44;
    if (fs == 48000) return m48;
    thread_local ErbMap custom;
    if (custom.fs != fs) custom = buildErbMap(fs);
    return custom;
}

struct StftFrames {
    int chs = 1;
    int outLen = 0;
    int pad = kStftSize;
    int numFrames = 0;
    std::vector<std::vector<Complex>> specL;
    std::vector<std::vector<Complex>> specR;
};

inline StftFrames forwardStft(const drum::Channels& pcm, int pad = kStftSize,
                              core::CancelToken* cancel = nullptr) {
    StftFrames st;
    if (pcm.empty() || pcm[0].empty()) return st;
    st.chs = std::min<int>(2, static_cast<int>(pcm.size()));
    st.outLen = static_cast<int>(pcm[0].size());
    st.pad = pad;
    const int paddedLen = st.outLen + 2 * pad;
    st.numFrames = std::max(1, (paddedLen - kStftSize) / kStftHop + 1);
    st.specL.assign(static_cast<std::size_t>(st.numFrames), std::vector<Complex>(kStftBins));
    if (st.chs == 2) {
        st.specR.assign(static_cast<std::size_t>(st.numFrames), std::vector<Complex>(kStftBins));
    }

    const auto& win = sqrtHann1024();
    std::vector<Complex> fftBuf(kStftSize);
    for (int f = 0; f < st.numFrames; ++f) {
        if (cancel && (f & 15) == 0) cancel->throwIfCancelled();
        const int start = f * kStftHop - pad;
        for (int c = 0; c < st.chs; ++c) {
            const auto& src = pcm[static_cast<std::size_t>(c)];
            for (int i = 0; i < kStftSize; ++i) {
                const int idx = start + i;
                const double v = (idx >= 0 && idx < st.outLen) ? src[static_cast<std::size_t>(idx)] : 0.0;
                fftBuf[static_cast<std::size_t>(i)] = v * win[static_cast<std::size_t>(i)];
            }
            fftRadix2(fftBuf, false);
            auto& dstSpec = (c == 0) ? st.specL[static_cast<std::size_t>(f)]
                                     : st.specR[static_cast<std::size_t>(f)];
            for (int k = 0; k < kStftBins; ++k) {
                dstSpec[static_cast<std::size_t>(k)] = fftBuf[static_cast<std::size_t>(k)];
            }
        }
    }
    return st;
}

inline std::vector<std::array<double, kErbBands>> computeErbEnergyMap(const StftFrames& st,
                                                                      const ErbMap& erbMap) {
    std::vector<std::array<double, kErbBands>> energy(static_cast<std::size_t>(st.numFrames));
    for (int f = 0; f < st.numFrames; ++f) {
        auto& row = energy[static_cast<std::size_t>(f)];
        row.fill(0.0);
        const auto& spL = st.specL[static_cast<std::size_t>(f)];
        for (int k = 1; k < kStftBins; ++k) {
            const auto& bw = erbMap.bins[static_cast<std::size_t>(k)];
            if (!bw.active) continue;
            double p = std::norm(spL[static_cast<std::size_t>(k)]);
            if (st.chs == 2) p += std::norm(st.specR[static_cast<std::size_t>(f)][static_cast<std::size_t>(k)]);
            row[static_cast<std::size_t>(bw.b0)] += bw.w0 * p;
            if (bw.w1 > 0.0) row[static_cast<std::size_t>(bw.b1)] += bw.w1 * p;
        }
    }
    return energy;
}

inline drum::Channels inverseStftOverlapAdd(const StftFrames& st, core::CancelToken* cancel = nullptr) {
    drum::Channels out(static_cast<std::size_t>(st.chs),
                       drum::Signal(static_cast<std::size_t>(st.outLen), 0.0));
    if (st.outLen <= 0 || st.numFrames <= 0) return out;

    const auto& win = sqrtHann1024();
    std::vector<double> normSum(static_cast<std::size_t>(st.outLen), 0.0);
    std::vector<Complex> ifftBuf(kStftSize);

    for (int f = 0; f < st.numFrames; ++f) {
        if (cancel && (f & 15) == 0) cancel->throwIfCancelled();
        const int start = f * kStftHop - st.pad;
        for (int i = 0; i < kStftSize; ++i) {
            const int idx = start + i;
            if (idx >= 0 && idx < st.outLen) {
                const double w = win[static_cast<std::size_t>(i)];
                normSum[static_cast<std::size_t>(idx)] += w * w;
            }
        }
        for (int c = 0; c < st.chs; ++c) {
            const auto& sp = (c == 0) ? st.specL[static_cast<std::size_t>(f)]
                                      : st.specR[static_cast<std::size_t>(f)];
            ifftBuf[0] = sp[0];
            ifftBuf[kStftSize / 2] = sp[kStftSize / 2];
            for (int k = 1; k < kStftSize / 2; ++k) {
                ifftBuf[static_cast<std::size_t>(k)] = sp[static_cast<std::size_t>(k)];
                ifftBuf[static_cast<std::size_t>(kStftSize - k)] = std::conj(sp[static_cast<std::size_t>(k)]);
            }
            fftRadix2(ifftBuf, true);
            auto& dst = out[static_cast<std::size_t>(c)];
            for (int i = 0; i < kStftSize; ++i) {
                const int idx = start + i;
                if (idx >= 0 && idx < st.outLen) {
                    dst[static_cast<std::size_t>(idx)] +=
                        ifftBuf[static_cast<std::size_t>(i)].real() * win[static_cast<std::size_t>(i)];
                }
            }
        }
    }

    for (int i = 0; i < st.outLen; ++i) {
        const double d = normSum[static_cast<std::size_t>(i)];
        if (d > 1e-12) {
            const double inv = 1.0 / d;
            for (int c = 0; c < st.chs; ++c) {
                out[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] *= inv;
            }
        }
    }
    return out;
}

} // namespace d2::rendering::detail
