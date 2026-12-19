#include "analysis.hpp"
#include "core.hpp"
#include "device.hpp"
#include "rendering.hpp"
#include "session.hpp"
#include "wav.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <numbers>
#include <numeric>
#include <random>
#include <stdexcept>
#include <string>

namespace {

namespace fs = std::filesystem;
constexpr double pi = std::numbers::pi;
int gPassed = 0;

void expect(bool ok, const char* name) {
    if (!ok) throw std::runtime_error(std::string("FAIL: ") + name);
    ++gPassed;
    std::cout << "PASS " << name << "\n";
}

template <class F>
bool throwsCode(F&& fn, d2::core::ErrorCode expected) {
    try {
        fn();
    } catch (const d2::core::EngineError& e) {
        return e.code() == expected;
    }
    return false;
}

double maxAbs(const drum::Channels& chs) {
    double m = 0.0;
    for (const auto& ch : chs) {
        for (double v : ch) m = std::max(m, std::abs(v));
    }
    return m;
}

double rmsSlice(const drum::Channels& chs, std::size_t start, std::size_t end) {
    double sum = 0.0;
    std::size_t count = 0;
    for (const auto& ch : chs) {
        const std::size_t hi = std::min(end, ch.size());
        for (std::size_t i = start; i < hi; ++i) {
            sum += ch[i] * ch[i];
            ++count;
        }
    }
    return count > 0 ? std::sqrt(sum / static_cast<double>(count)) : 0.0;
}

drum::Channels makeImpulseDecay(int fs, int lenFrames, double freqHz, double decayMs,
                                double amp = 0.7) {
    drum::Signal s(static_cast<std::size_t>(lenFrames), 0.0);
    for (int i = 0; i < lenFrames; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(fs);
        const double env = std::exp(-t / (decayMs / 1000.0));
        s[static_cast<std::size_t>(i)] = amp * env * std::sin(2.0 * pi * freqHz * t);
    }
    return {std::move(s)};
}

void testP1WavAndPipeline(const fs::path& tmpDir) {
    std::cout << "--- P1: WAV IO, Coordinates, A/B/C/D, UTF-8 ---\n";
    const int fs = 48000;
    const int n = fs / 2;
    drum::Channels stereo(2, drum::Signal(n, 0.0));
    stereo[0][100] = 0.72;
    stereo[1][100] = -0.72; // anti-phase
    for (int i = 0; i < n; ++i) {
        stereo[0][i] += 0.15 * std::sin(2.0 * pi * 440.0 * i / fs);
        stereo[1][i] -= 0.15 * std::sin(2.0 * pi * 440.0 * i / fs);
    }

    // Korean + space path round-trip for Float32, Pcm24, Pcm16
    const fs::path korDir = tmpDir / fs::path(u8"테스트 폴더");
    fs::create_directories(korDir);
    for (auto fmt : {d2::io::WavFormat::Float32, d2::io::WavFormat::Pcm24, d2::io::WavFormat::Pcm16}) {
        const auto p = korDir / fs::path(u8"입력 음원.wav");
        const auto wr = d2::io::writeWavAtomic(p, stereo, fs, fmt, false);
        const auto vr = d2::io::verifyWavFile(wr.finalPath, fs, 2, n);
        expect(vr.frames == n && vr.channels == 2 && vr.sampleRate == fs, "WAV format roundtrip");
    }

    // Rejection: corrupt header
    const fs::path badPath = tmpDir / "corrupt.wav";
    {
        std::ofstream bad(badPath, std::ios::binary);
        bad << "NOT_A_WAV_FILE_AT_ALL";
    }
    expect(throwsCode([&] { (void)d2::io::WavSourceReader(badPath, d2::core::Role::Source); },
                      d2::core::ErrorCode::UnsupportedFormat),
           "corrupt WAV rejected");

    // Rejection: non-finite PCM & peak > 1.0
    drum::Channels nanBuf = {{0.0, std::numeric_limits<double>::quiet_NaN(), 0.0}};
    nanBuf[0].resize(fs / 10, 0.0);
    expect(throwsCode([&] { d2::io::MemorySourceReader(nanBuf, fs, d2::core::Role::Source); },
                      d2::core::ErrorCode::InvalidPcm),
           "NaN PCM rejected");

    drum::Channels hotBuf = {drum::Signal(fs / 10, 0.0)};
    hotBuf[0][50] = 1.4;
    expect(throwsCode([&] { d2::io::MemorySourceReader(hotBuf, fs, d2::core::Role::Source); },
                      d2::core::ErrorCode::PeakOverRange),
           "peak > 1.0 rejected without attenuation");
    d2::io::ReadOptions allowAtten;
    allowAtten.allowCommonAttenuation = true;
    d2::io::MemorySourceReader attenReader(hotBuf, fs, d2::core::Role::Source, {}, allowAtten);
    expect(std::abs(attenReader.info().commonAttenuation - (1.0 / 1.4)) < 1e-9,
           "common attenuation recorded");

    // Resampling 96kHz -> 48kHz preserves frame mapping & onset (<5ms)
    const int src96 = 96000;
    drum::Channels sig96 = {drum::Signal(src96 / 2, 0.0)};
    sig96[0][src96 / 4] = 0.85;
    d2::io::MemorySourceReader resamp(sig96, src96, d2::core::Role::Source);
    expect(resamp.info().engineHz == 48000 && resamp.info().engineFrames == 24000,
           "96kHz resampled to 48kHz exact frame count");
    drum::Channels probeBuf = {drum::Signal(24000, 0.0)};
    resamp.read(0, 24000, probeBuf, 0);
    const auto peakIt = std::max_element(probeBuf[0].begin(), probeBuf[0].end());
    const auto peakPos = std::distance(probeBuf[0].begin(), peakIt);
    expect(std::abs(peakPos - 12000) < 240, "resampler preserves onset within 5ms");

    // Silence -> 0 candidates, silent flag
    drum::Channels sil = {drum::Signal(fs / 2, 0.0)};
    d2::io::MemorySourceReader silReader(sil, fs, d2::core::Role::Source);
    const auto silIdx = d2::analysis::scanSource(silReader);
    expect(silIdx.silent && silIdx.candidates.empty(), "silence produces zero candidates");

    // A/B/C/D variants + C equals preserved Lab + audition gain leaves production untouched
    d2::io::MemorySourceReader stReader(stereo, fs, d2::core::Role::Source);
    const auto stIdx = d2::analysis::scanSource(stReader);
    expect(!stIdx.candidates.empty(), "source yields candidates without target");
    const auto& cand = stIdx.candidates[0];
    const auto win =
        d2::analysis::gatherWindow(stReader, stIdx.probes[cand.binIndex], cand.attack);
    const auto parts = d2::core::ref::split(win.pcm, fs);
    const auto prod = d2::rendering::renderABCDVariants(win, parts, fs, {});
    const auto labC = d2::core::ref::preview(parts, fs, win.hit, fs / 5, {});
    expect(prod.buffers[2] == labC, "variant C byte-exact equals drum::preview");
    const auto prodSnapshot = prod.buffers;
    const auto aud = d2::rendering::matchAuditionLoudness(prod, fs);
    expect(aud.valid && prod.buffers == prodSnapshot,
           "matchAudition does not mutate production buffers");
    expect(maxAbs(aud.matched[0]) <= 0.950001 && maxAbs(aud.matched[2]) <= 0.950001,
           "audition buffers respect 0.95 ceiling");

    // Atomic export collision avoidance (EX-05)
    const fs::path colPath = tmpDir / "collide.wav";
    const auto c1 = d2::io::writeWavAtomic(colPath, stereo, fs, d2::io::WavFormat::Float32, true);
    const auto c2 = d2::io::writeWavAtomic(colPath, stereo, fs, d2::io::WavFormat::Float32, true);
    expect(c1.finalPath != c2.finalPath && fs::exists(c1.finalPath) && fs::exists(c2.finalPath),
           "collision avoided with suffix");
}

void testP2SessionCacheFlux() {
    std::cout << "--- P2: Determinism, Revisions, Cache, Flux, Macros ---\n";
    const int fs = 48000;
    const int n = fs;
    // Constant-RMS timbre shift: 220 Hz sine first half, white-like burst second half at same RMS
    drum::Signal timbreShift(n, 0.0);
    std::mt19937 rng(42);
    std::uniform_real_distribution<double> uni(-1.0, 1.0);
    for (int i = 0; i < n / 2; ++i) {
        timbreShift[i] = 0.2 * std::sin(2.0 * pi * 220.0 * i / fs);
    }
    const double targetRms = 0.2 / std::sqrt(2.0);
    double noiseSq = 0.0;
    for (int i = n / 2; i < n; ++i) {
        const double v = uni(rng);
        timbreShift[i] = v;
        noiseSq += v * v;
    }
    const double noiseRms = std::sqrt(noiseSq / (n / 2));
    for (int i = n / 2; i < n; ++i) timbreShift[i] *= (targetRms / noiseRms);

    d2::io::MemorySourceReader r1({timbreShift}, fs, d2::core::Role::Source);
    const auto idx1 = d2::analysis::scanSource(r1);
    const auto idx2 = d2::analysis::scanSource(r1);
    const auto idx3 = d2::analysis::scanSource(r1);
    expect(idx1.candidates.size() == idx2.candidates.size() &&
               idx2.candidates.size() == idx3.candidates.size() &&
               idx1.candidates[0].id == idx3.candidates[0].id,
           "deterministic candidate IDs across 3 runs");

    const auto fluxRows = d2::analysis::analyzeMultiBandFlux(r1);
    const std::size_t transitionBin = static_cast<std::size_t>((n / 2) / (fs / 100));
    double maxFluxNearTransition = 0.0;
    for (std::size_t i = transitionBin - 2; i <= std::min(fluxRows.size() - 1, transitionBin + 2);
         ++i) {
        maxFluxNearTransition = std::max(maxFluxNearTransition, fluxRows[i].multiBandFlux);
    }
    expect(maxFluxNearTransition > fluxRows[10].multiBandFlux * 2.0,
           "multi-band flux catches constant-RMS timbre shift");

    // Sensitivity re-selection without re-decoding (MX-07)
    const auto sensLow = d2::analysis::selectCandidates(r1, idx1.probes, {12, 10.0});
    const auto sensHigh = d2::analysis::selectCandidates(r1, idx1.probes, {12, 95.0});
    expect(sensHigh.size() >= sensLow.size(), "sensitivity re-selection works on existing probes");

    // Reverse-order completion A->B->C where C finishes first, A finishes last (SS-02, SS-03)
    d2::session::SessionController ctrl;
    const auto sA = ctrl.acceptSource("fp-A");
    const auto sB = ctrl.acceptSource("fp-B");
    const auto sC = ctrl.acceptSource("fp-C");
    expect(ctrl.tryPublish({sC, "c1", "C", false}), "C accepted");
    expect(!ctrl.tryPublish({sB, "b1", "B", false}), "stale B rejected");
    expect(!ctrl.tryPublish({sA, "a1", "A", false}), "stale A rejected");
    expect(ctrl.lastPublished()->label == "C", "C remains published after out-of-order completion");

    // Target change preserves SOURCE and locks (RS-01, SS-01)
    ctrl.setCandidateLocked("c1", true);
    const auto beforeTgt = ctrl.stamp();
    const auto afterTgt = ctrl.acceptTarget("tgt-1");
    expect(afterTgt.source == beforeTgt.source && afterTgt.target == beforeTgt.target + 1 &&
               ctrl.isCandidateLocked("c1"),
           "target change preserves source revision and locks");

    // Coalesced Undo/Redo never decrements revisions (UI-04)
    const auto rStart = ctrl.stamp().controls;
    auto m = ctrl.macros();
    m.identity = 0.2;
    ctrl.updateMacros(m, true); // drag start
    m.identity = 0.8;
    ctrl.updateMacros(m, false); // drag continue (coalesced)
    expect(ctrl.undoDepth() >= 1 && ctrl.macros().identity == 0.8, "drag coalesced");
    expect(ctrl.undo() && ctrl.macros().identity == 0.55, "undo restores pre-drag identity");
    expect(ctrl.stamp().controls > rStart, "undo issues monotonic higher controlRevision");

    // ComponentCache LRU + cancel refusal (SS-05)
    d2::session::ComponentCache cache(1024);
    d2::core::CacheKey k1{"fp", d2::core::Role::Source, 0, 100, 48000, 48000, 1, "r1", "a1", "c1"};
    d2::core::CacheKey k2{"fp", d2::core::Role::Source, 0, 100, 48000, 48000, 1, "r1", "a1", "c2"};
    auto v1 = std::make_shared<d2::session::CachedComponent>();
    v1->approxBytes = 600;
    auto v2 = std::make_shared<d2::session::CachedComponent>();
    v2->approxBytes = 600;
    d2::core::CancelToken cancelled;
    cancelled.cancel();
    expect(!cache.put(k1, v1, &cancelled), "cancelled entry not published to cache");
    expect(cache.put(k1, v1) && cache.put(k2, v2), "LRU cache accepts entries");
    expect(cache.evictions() == 1 && !cache.get(k1) && cache.get(k2) != nullptr,
           "LRU evicts oldest entry");
}

void testP3MaterialAndMacros() {
    std::cout << "--- P3: Material XY & Macros ---\n";
    const int fs = 48000;
    auto kick = makeImpulseDecay(fs, fs / 2, 140.0, 90.0, 0.8);
    // Add sustained tonal tail for Mechanical/Alien differentiation
    for (int i = 0; i < fs / 2; ++i) {
        kick[0][i] += 0.15 * std::sin(2.0 * pi * 620.0 * i / fs);
    }
    d2::io::MemorySourceReader reader(kick, fs, d2::core::Role::Source);
    const auto win = d2::analysis::gatherWindow(reader, {0, fs / 100, 0.5, 0.5, 2.0}, true);
    const auto parts = d2::core::ref::split(win.pcm, fs);

    // Center AUTO with DIRT=0 equals Lab C exactly
    d2::rendering::MacroSettings center;
    center.dirt = 0.0;
    const auto matCenter = d2::rendering::renderMaterial(win, parts, fs, center);
    const auto labC = d2::core::ref::preview(parts, fs, win.hit, fs / 5, center.toLabSettings());
    expect(matCenter == labC, "AUTO center with DIRT=0 preserves Lab C exactly");

    // Each isolated corner is finite, peak <= 0.95, and distinct from bypass
    for (auto dir : {d2::rendering::MaterialDirection::Mechanical,
                     d2::rendering::MaterialDirection::Digital,
                     d2::rendering::MaterialDirection::Degraded,
                     d2::rendering::MaterialDirection::Alien}) {
        auto m = center;
        m.character = 0.8;
        m.dirt = (dir == d2::rendering::MaterialDirection::Degraded) ? 0.5 : 0.0;
        const auto out = d2::rendering::renderSingleDirection(win, parts, fs, dir, 1.0, m);
        expect(maxAbs(out) <= 0.950001 && out != labC, "isolated material corner active & bounded");
    }

    // DIRT=0 vs DIRT=1 separation on Degraded
    auto deg0 = center;
    deg0.materialX = -1.0;
    deg0.materialY = 1.0;
    deg0.dirt = 0.0;
    auto deg1 = deg0;
    deg1.dirt = 1.0;
    const auto outDeg0 = d2::rendering::renderMaterial(win, parts, fs, deg0);
    const auto outDeg1 = d2::rendering::renderMaterial(win, parts, fs, deg1);
    expect(outDeg0 != outDeg1, "DIRT=0 vs DIRT=1 cleanly separated");

    // Silence stays exact silence in all corners
    drum::Channels sil = {drum::Signal(fs / 2, 0.0)};
    d2::io::MemorySourceReader silR(sil, fs, d2::core::Role::Source);
    const auto silWin = d2::analysis::gatherWindow(silR, {0, fs / 100, 0.0, 0.0, 0.0}, false);
    const auto silParts = d2::core::ref::split(silWin.pcm, fs);
    auto allCorners = center;
    allCorners.materialX = 1.0;
    allCorners.materialY = 1.0;
    allCorners.dirt = 1.0;
    expect(maxAbs(d2::rendering::renderMaterial(silWin, silParts, fs, allCorners)) == 0.0,
           "silence stays exact silence under full Material/DIRT");
}

void testP4Resynth() {
    std::cout << "--- P4: RESYNTH TargetAnalysis & Validation ---\n";
    const int fs = 48000;
    // Build SOURCE with two distinct hits: low body + high tick
    drum::Signal src(fs, 0.0);
    auto low = makeImpulseDecay(fs, fs / 5, 110.0, 120.0, 0.85)[0];
    auto high = makeImpulseDecay(fs, fs / 5, 4200.0, 50.0, 0.75)[0];
    std::copy(low.begin(), low.end(), src.begin());
    std::copy(high.begin(), high.end(), src.begin() + fs / 2);

    d2::io::MemorySourceReader srcR({src}, fs, d2::core::Role::Source);
    const auto srcIdx = d2::analysis::scanSource(srcR);
    std::vector<d2::rendering::SourceMaterial> pool;
    for (const auto& c : srcIdx.candidates) {
        const auto w = d2::analysis::gatherWindow(srcR, srcIdx.probes[c.binIndex], c.attack);
        d2::rendering::SourceMaterial sm;
        sm.candidateId = c.id;
        sm.impactFrame = w.base + w.hit;
        sm.localHit = w.hit;
        sm.parts = d2::core::ref::split(w.pcm, fs);
        sm.timbre = c.timbre;
        pool.push_back(std::move(sm));
    }

    // Two TARGETs with identical onset & strength, different decay (20ms vs 160ms) (RS-05)
    auto tgtShort = makeImpulseDecay(fs, fs / 2, 160.0, 20.0, 0.9);
    auto tgtLong = makeImpulseDecay(fs, fs / 2, 160.0, 160.0, 0.9);
    d2::io::MemorySourceReader tgtShortR(tgtShort, fs, d2::core::Role::Target);
    d2::io::MemorySourceReader tgtLongR(tgtLong, fs, d2::core::Role::Target);
    const auto taShort = d2::analysis::analyzeTarget(tgtShortR);
    const auto taLong = d2::analysis::analyzeTarget(tgtLongR);

    d2::rendering::MacroSettings macros;
    const auto outShort = d2::rendering::renderResynth(taShort, pool, fs, 1.0, macros);
    const auto outLong = d2::rendering::renderResynth(taLong, pool, fs, 1.0, macros);
    expect(outShort.ok && outLong.ok, "resynth succeeds on both targets");
    expect(static_cast<d2::core::Frame>(outShort.pcm[0].size()) == taShort.durationFrames,
           "resynth output length equals target length");
    const double tailShort = rmsSlice(outShort.pcm, fs / 15, fs / 4);
    const double tailLong = rmsSlice(outLong.pcm, fs / 15, fs / 4);
    expect(tailLong > tailShort * 1.35, "same-onset different-decay targets yield distinct tails");

    // Silent TARGET -> exact silence <= 1e-8 (RS-06)
    drum::Channels tgtSil = {drum::Signal(fs / 2, 0.0)};
    d2::io::MemorySourceReader tgtSilR(tgtSil, fs, d2::core::Role::Target);
    const auto taSil = d2::analysis::analyzeTarget(tgtSilR);
    const auto outSil = d2::rendering::renderResynth(taSil, pool, fs, 1.0, macros);
    expect(maxAbs(outSil.pcm) <= 1e-8 && outSil.status == d2::core::ErrorCode::TargetSilent,
           "silent target produces exact silence");

    // Silent SOURCE -> refuses synthetic fallback (PR-04, RS-08)
    const auto outNoSrc = d2::rendering::renderResynth(taLong, {}, fs, 1.0, macros);
    expect(!outNoSrc.ok && outNoSrc.status == d2::core::ErrorCode::Silent &&
               maxAbs(outNoSrc.pcm) <= 1e-8,
           "empty source refuses synthetic fallback");

    // Anti-phase stereo TARGET preserves energy (RS-04)
    drum::Channels antiTgt(2, tgtLong[0]);
    for (double& v : antiTgt[1]) v = -v;
    d2::io::MemorySourceReader antiR(antiTgt, fs, d2::core::Role::Target);
    const auto taAnti = d2::analysis::analyzeTarget(antiR);
    expect(!taAnti.silent && !taAnti.events.empty(), "anti-phase stereo target preserves energy");

    // Cross-sample-rate TARGET (44.1kHz -> 48kHz SOURCE) preserves exact wall-clock duration & onset
    const int tgt44Hz = 44100;
    drum::Channels tgt44 = {drum::Signal(tgt44Hz * 2, 0.0)};
    auto hit44 = makeImpulseDecay(tgt44Hz, tgt44Hz / 5, 160.0, 90.0, 0.9)[0];
    std::copy(hit44.begin(), hit44.end(), tgt44[0].begin() + tgt44Hz); // onset at exactly 1.000s
    d2::io::MemorySourceReader tgt44R(tgt44, tgt44Hz, d2::core::Role::Target);
    const auto ta44 = d2::analysis::analyzeTarget(tgt44R);
    const auto out44 = d2::rendering::renderResynth(ta44, pool, fs, 0.7, macros);
    expect(out44.ok &&
               std::llabs(static_cast<d2::core::Frame>(out44.pcm[0].size()) -
                          static_cast<d2::core::Frame>(fs * 2)) <= 2,
           "cross-rate resynth preserves exact wall-clock duration (44.1k->48k)");
    expect(!out44.placements.empty() &&
               std::llabs(out44.placements[0].targetOnsetFrame - static_cast<d2::core::Frame>(fs)) <=
                   fs / 100,
           "cross-rate resynth preserves exact wall-clock onset timing");

    // Global energy floor filters out noise-floor silent-intro candidates
    drum::Signal noisyIntro(fs * 3, 0.0);
    for (int i = 0; i < fs; ++i) noisyIntro[static_cast<std::size_t>(i)] = (i % 17 == 0) ? 5e-5 : 0.0;
    std::copy(low.begin(), low.end(), noisyIntro.begin() + fs * 2);
    d2::io::MemorySourceReader niR({noisyIntro}, fs, d2::core::Role::Source);
    const auto niIdx = d2::analysis::scanSource(niR);
    bool anySilentIntroCand = false;
    for (const auto& c : niIdx.candidates) {
        if (c.binStartFrame < fs) anySilentIntroCand = true;
    }
    expect(!anySilentIntroCand && !niIdx.candidates.empty(),
           "global energy floor rejects -86dBFS silent-intro candidates");

    // Per-shot normalization prevents ultra-quiet SOURCE candidate from crushing RESYNTH level
    drum::Signal quietHit = makeImpulseDecay(fs, fs / 5, 220.0, 100.0, 0.02)[0];
    d2::io::MemorySourceReader qR({quietHit}, fs, d2::core::Role::Source);
    const auto qIdx = d2::analysis::scanSource(qR);
    std::vector<d2::rendering::SourceMaterial> qPool;
    for (const auto& c : qIdx.candidates) {
        const auto w = d2::analysis::gatherWindow(qR, qIdx.probes[c.binIndex], c.attack);
        d2::rendering::SourceMaterial sm;
        sm.candidateId = c.id;
        sm.impactFrame = w.base + w.hit;
        sm.localHit = w.hit;
        sm.parts = d2::core::ref::split(w.pcm, fs);
        sm.timbre = c.timbre;
        qPool.push_back(std::move(sm));
    }
    const auto outNorm = d2::rendering::renderResynth(taLong, qPool, fs, 0.7, macros);
    expect(outNorm.ok && outNorm.peak >= 0.08,
           "resynth per-shot normalization restores healthy level from quiet source");
}

void testDeviceBridge() {
    std::cout << "--- Device: Lock-free SPSC PlaybackBridge ---\n";
    d2::device::PlaybackBridge<4> bridge;
    std::array<float, 64> outL{}, outR{};
    bridge.processBlock(outL.data(), outR.data(), 64);
    expect(outL[0] == 0.0f && outR[63] == 0.0f, "idle callback outputs zeros");

    std::array<float, 64> src{};
    src.fill(0.5f);
    expect(bridge.submitBuffer(src.data(), nullptr, 64, 1, 1), "submit buffer 1");
    expect(bridge.submitBuffer(src.data(), nullptr, 64, 1, 2), "submit buffer 2");
    expect(bridge.submitBuffer(src.data(), nullptr, 64, 1, 3), "submit buffer 3");
    expect(!bridge.submitBuffer(src.data(), nullptr, 64, 1, 4),
           "pool saturation rejects without overwriting active slot");
    bridge.processBlock(outL.data(), outR.data(), 64);
    expect(outL[0] == 0.5f && outR[0] == 0.5f, "callback plays latest submitted buffer");
    expect(bridge.reclaimRetired() >= 2, "worker reclaims retired slots");
}

} // namespace

int main() try {
    const fs::path tmpDir = fs::temp_directory_path() / "drumulizer_v2_tests";
    fs::remove_all(tmpDir);
    fs::create_directories(tmpDir);

    testP1WavAndPipeline(tmpDir);
    testP2SessionCacheFlux();
    testP3MaterialAndMacros();
    testP4Resynth();
    testDeviceBridge();

    fs::remove_all(tmpDir);
    std::cout << "ALL " << gPassed << " V2 CHECKS PASSED\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << "\n";
    return 1;
}
