#include "analysis.hpp"
#include "sha256.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <limits>
#include <numbers>
#include <sstream>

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

} // namespace

std::string makeCandidateId(const std::string& fingerprint, core::Frame firstSourceFrame,
                            core::Frame endSourceFrame, core::Frame binStartFrame, bool attack,
                            std::string_view analysisVersion) {
    std::ostringstream key;
    key << fingerprint << "|" << firstSourceFrame << ":" << endSourceFrame << "|" << binStartFrame
        << "|" << (attack ? "atk" : "sus") << "|" << analysisVersion;
    return (attack ? "atk-" : "sus-") + core::Sha256::hashString(key.str()).substr(0, 12);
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
            // Energy sum across channels so anti-phase stereo never cancels (RS-04).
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

std::vector<CandidateEntry> selectCandidates(const io::SourceReader& reader,
                                             std::span<const drum::Probe> probes,
                                             const IndexOptions& opts) {
    const auto& inf = reader.info();
    const int regions = std::clamp(opts.regions, 1, 64);
    const double sens = std::clamp(opts.sensitivity, 0.0, 100.0);

    std::vector<drum::Candidate> raw;
    if (std::abs(sens - 50.0) < 1e-6) {
        raw = core::ref::shortlist(probes, regions);
    } else {
        // Sensitivity-aware selection on the exact same Probe index without re-decoding (MX-07).
        const double riseMin = std::clamp(0.18 + (50.0 - sens) * 0.0024, 0.05, 0.40);
        const double floorScale = std::clamp(0.01 * std::pow(10.0, (50.0 - sens) / 100.0), 0.001, 0.1);
        const int count = static_cast<int>(probes.size());
        if (count > 0) {
            auto available = [&](int i) {
                for (const auto& p : raw) {
                    if (std::abs(p.start - probes[i].start) < 5 * probes[0].bin) return false;
                }
                return true;
            };
            for (int r = 0; r < regions; ++r) {
                const int start = r * count / regions;
                const int end = (r + 1) * count / regions;
                double floor = 1e-5;
                for (int i = start; i < end; ++i) {
                    floor = std::max(floor, probes[i].rms * floorScale);
                }
                for (bool attack : {true, false}) {
                    int best = -1;
                    double score = -1.0;
                    for (int i = start; i < end; ++i) {
                        const auto& b = probes[i];
                        if (b.rms < floor || !available(i)) continue;
                        const double rise = b.novelty / b.rms;
                        if (attack && (rise < riseMin || (i == 0 && b.crest < 2.0))) continue;
                        if (!attack && (rise > 0.15 || i + 1 == count || probes[i + 1].rms < b.rms * 0.55)) {
                            continue;
                        }
                        const double s =
                            attack ? rise * (1.0 + std::min(10.0, b.crest) * 0.1)
                                   : b.rms / (1.0 + std::abs(b.rms - probes[i + 1].rms) / b.rms);
                        if (s > score) {
                            best = i;
                            score = s;
                        }
                    }
                    if (best >= 0) raw.push_back({probes[best].start, attack, score});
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
        // Reject noise-floor / silent-intro candidates chosen solely by local region floors.
        if (probe.rms < globalFloor) continue;
        auto win = gatherWindow(reader, probe, cand.attack);

        CandidateEntry e;
        e.id = makeCandidateId(inf.contentFingerprint, inf.firstSourceFrame, inf.endSourceFrame,
                               cand.start, cand.attack);
        e.attack = cand.attack;
        e.binIndex = binIdx;
        e.binStartFrame = cand.start;
        e.impactFrame = win.base + win.hit;
        e.score = cand.score;
        e.timbre = computeTimbreFeatures(win.pcm, inf.engineHz, win.hit, inf.engineHz / 10);
        entries.push_back(std::move(e));
    }
    return entries;
}

SourceIndex scanSource(const io::SourceReader& reader, const IndexOptions& opts,
                       core::CancelToken* cancel) {
    const auto& inf = reader.info();
    const auto t0 = Clock::now();

    drum::Scan scan(inf.engineHz);
    std::vector<drum::Probe> probes;
    probes.reserve(static_cast<std::size_t>((inf.engineFrames + inf.engineHz / 100) /
                                            std::max(1, inf.engineHz / 100)));

    constexpr core::Frame kBlock = 8192;
    drum::Channels block(static_cast<std::size_t>(inf.channels), drum::Signal(kBlock, 0.0));
    double maxRms = 0.0;

    for (core::Frame off = 0; off < inf.engineFrames; off += kBlock) {
        if (cancel) cancel->throwIfCancelled();
        const core::Frame take = std::min(kBlock, inf.engineFrames - off);
        const core::Frame got = reader.read(off, take, block, 0);
        if (got != take) {
            throw core::EngineError(core::ErrorCode::ReadShort, "Short read during scanSource");
        }
        const auto left = drum::View(block[0]).first(static_cast<std::size_t>(take));
        const auto right =
            (inf.channels == 2) ? drum::View(block[1]).first(static_cast<std::size_t>(take))
                                : drum::View{};
        scan.push(left, right, probes);
    }
    scan.finish(probes);
    for (const auto& p : probes) maxRms = std::max(maxRms, p.rms);

    const auto t1 = Clock::now();
    auto candidates = (maxRms <= 1e-10) ? std::vector<CandidateEntry>{}
                                        : selectCandidates(reader, probes, opts);
    const auto t2 = Clock::now();

    SourceIndex idx;
    idx.decodedOrigin = inf.decodedOrigin;
    idx.contentFingerprint = inf.contentFingerprint;
    idx.firstSourceFrame = inf.firstSourceFrame;
    idx.endSourceFrame = inf.endSourceFrame;
    idx.sourceHz = inf.sourceHz;
    idx.engineHz = inf.engineHz;
    idx.channels = inf.channels;
    idx.engineFrames = inf.engineFrames;
    idx.probes = std::move(probes);
    idx.candidates = std::move(candidates);
    idx.silent = (maxRms <= 1e-10);
    idx.scanMs = elapsedMs(t0, t1);
    idx.shortlistMs = elapsedMs(t1, t2);
    return idx;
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

TargetEvent limitObservation(const TargetEvent &input, double durationMs) {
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
    for (double &power : e.bandEnergy)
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

TargetEvent measureEvent(const drum::Channels &pcm, int fs, int onset, int length) {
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
        for (auto &ch : pcm) {
            for (int i = 0; i < size; ++i) {
                int t = center + i - size / 2;
                buf[i] = (t >= 0 && t < length) ? hann[i] * ch[onset + t] : 0.0;
            }
            fftRadix2(buf);
            for (int k = 1; k <= size / 2; ++k)
                row[bandIndexForHz(double(k) * fs / size)] += std::norm(buf[k]);
        }
        raw.bandPower.push_back(row);
    }
    return limitObservation(raw, raw.observedMs);
}

TargetAnalysis analyzeTarget(const io::SourceReader& targetReader, core::CancelToken* cancel) {
    const auto& inf = targetReader.info();
    const int fs = inf.engineHz;
    const int hop = std::max(1, fs / 200); // 5ms analysis frame (FIX-08: detects tight double hits)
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

        // Measure RMS across the exact same kFft window as the spectrum so impacts in the
        // second half of the FFT frame are never discarded (FIX-08).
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

        // Energy-summed L/R per band so anti-phase stereo is preserved (RS-04).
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

    // Multi-band positive spectral flux + RMS rise with 25ms refractory period (FIX-08).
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
    const core::Frame minGap = static_cast<core::Frame>(fs * 25 / 1000); // 25ms (FIX-08)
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
        // Pick exact sample peak/onset inside the same kFft window where the flux peak appeared.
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
        // Walk back to start of rising edge (15% of local peak) within 4ms for tight attack alignment.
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
        drum::Channels eventPcm(inf.channels, drum::Signal(length));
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
