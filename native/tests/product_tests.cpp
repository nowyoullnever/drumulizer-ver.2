#include "analysis.hpp"
#include "app_service.hpp"
#include "core.hpp"
#include "loop_player.hpp"
#include "rendering.hpp"
#include "rhythm.hpp"
#include "wav.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <numbers>
#include <vector>

namespace {

int gPassed = 0;
int gFailed = 0;

void expect(bool cond, const char* msg) {
    if (cond) {
        ++gPassed;
    } else {
        ++gFailed;
        std::cerr << "FAIL: " << msg << "\n";
    }
}

drum::Channels makeImpulseDecay(int fs, int len, double hz, double tauMs, double amp) {
    drum::Signal s(static_cast<std::size_t>(len), 0.0);
    const double pi = std::numbers::pi;
    for (int i = 0; i < len; ++i) {
        const double t = double(i) / fs;
        s[static_cast<std::size_t>(i)] =
            amp * std::exp(-(t * 1000.0) / tauMs) * std::sin(2.0 * pi * hz * t);
    }
    return {s};
}

double maxAbsDiff(const drum::Channels& a, const drum::Channels& b) {
    if (a.size() != b.size()) return -1.0;
    double d = 0.0;
    for (std::size_t c = 0; c < a.size(); ++c) {
        if (a[c].size() != b[c].size()) return -1.0;
        for (std::size_t i = 0; i < a[c].size(); ++i) {
            d = std::max(d, std::abs(a[c][i] - b[c][i]));
        }
    }
    return d;
}

void testFixes01to05() {
    std::cout << "--- FIX-01..05 Regression Tests (Product Spec verification) ---\n";
    for (int fs : {44100, 48000}) {
        d2::analysis::CandidateWindow w;
        w.hit = fs / 5;
        w.pcm = {drum::Signal(static_cast<std::size_t>(fs / 2), 0.0)};
        w.pcm[0][static_cast<std::size_t>(w.hit)] = 0.6;
        auto sep = d2::core::ref::split(w.pcm, fs);

        d2::rendering::SourceMaterial src;
        src.candidateId = "probe";
        src.parts = sep;
        src.localHit = w.hit;
        src.timbre.bandEnergy = {0.25, 0.25, 0.25, 0.25};
        std::vector<d2::rendering::SourceMaterial> pool{src};

        d2::analysis::TargetAnalysis tg;
        tg.durationFrames = fs / 2;
        tg.channels = 1;
        tg.engineHz = fs;
        d2::analysis::TargetEvent ev;
        ev.onsetFrame = fs / 10;
        ev.strength = 0.8;
        ev.bandEnergy = {0.7, 0.2, 0.08, 0.02};
        ev.bandDecayMs = {110, 70, 45, 30};
        ev.bandDecayMeasured = {true, true, true, true};
        tg.events.push_back(ev);

        d2::rendering::MacroSettings base, alt;
        alt.materialX = -1.0;
        alt.materialY = -1.0;
        alt.dirt = 0.45;
        alt.character = 0.9;

        const auto a = d2::rendering::renderResynth(tg, pool, fs, 0.7, base);
        const auto b = d2::rendering::renderResynth(tg, pool, fs, 0.7, alt);
        expect(a.ok && b.ok, "FIX-01/02 renderResynth succeeds");

        const auto& pcm = a.pcm.front();
        const auto peakIt = std::max_element(pcm.begin(), pcm.end(),
                                             [](double l, double r) { return std::abs(l) < std::abs(r); });
        const auto lag = (peakIt - pcm.begin()) - ev.onsetFrame;
        expect(lag == 0, "FIX-01 zero-frame lag at same rate (no 88/96 lead-in delay)");

        const double rDelta = maxAbsDiff(a.pcm, b.pcm);
        expect(rDelta > 0.01, "FIX-02 MATERIAL/DIRT/CHARACTER actually reach renderResynth");

        bool threw70 = false;
        try { (void)d2::rendering::renderResynth(tg, pool, fs, 70.0, base); }
        catch (const d2::core::EngineError& e) { threw70 = (e.code() == d2::core::ErrorCode::FidelityInvalid); }
        expect(threw70, "FIX-03 fidelity=70 rejected with FidelityInvalid (never clamped to 1)");

        bool threwNan = false;
        try { (void)d2::rendering::validateFidelity(std::numeric_limits<double>::quiet_NaN()); }
        catch (const d2::core::EngineError&) { threwNan = true; }
        expect(threwNan, "FIX-03 fidelity=NaN rejected");
    }

    // FIX-05: silent target vs non-silent no-event target
    const int fs = 48000;
    d2::analysis::TargetAnalysis tSil, tNoEv;
    tSil.durationFrames = fs / 2; tSil.engineHz = fs; tSil.silent = true;
    tNoEv.durationFrames = fs / 2; tNoEv.engineHz = fs; tNoEv.silent = false;
    auto dummy = makeImpulseDecay(fs, fs / 2, 160.0, 80.0, 0.6);
    d2::rendering::SourceMaterial sm;
    sm.candidateId = "d";
    sm.localHit = fs / 10;
    sm.parts = d2::core::ref::split(dummy, fs);
    sm.timbre.bandEnergy = {0.5, 0.3, 0.1, 0.1};
    std::vector<d2::rendering::SourceMaterial> smPool{sm};
    const auto rSil = d2::rendering::renderResynth(tSil, smPool, fs, 0.7, {});
    const auto rNoEv = d2::rendering::renderResynth(tNoEv, smPool, fs, 0.7, {});
    expect(rSil.status == d2::core::ErrorCode::TargetSilent, "FIX-05 silent target -> TargetSilent");
    expect(!rNoEv.ok && rNoEv.status == d2::core::ErrorCode::TargetNoEvents,
           "FIX-05 non-silent no-event target -> TargetNoEvents");

    // FIX-08: tight double-hit (35ms apart) detection
    drum::Signal dbl(fs, 0.0);
    auto h1 = makeImpulseDecay(fs, fs / 10, 180.0, 20.0, 0.85)[0];
    auto h2 = makeImpulseDecay(fs, fs / 10, 320.0, 20.0, 0.85)[0];
    std::copy(h1.begin(), h1.end(), dbl.begin() + fs / 5);
    std::copy(h2.begin(), h2.end(), dbl.begin() + fs / 5 + (fs * 35 / 1000));
    d2::io::MemorySourceReader dR({dbl}, fs, d2::core::Role::Target);
    const auto taDbl = d2::analysis::analyzeTarget(dR);
    expect(taDbl.events.size() >= 2, "FIX-08 detects tight 35ms double-hit events");
    if (taDbl.events.size() < 2) {
        std::cerr << "  DEBUG taDbl.events.size()=" << taDbl.events.size()
                  << " envSize=" << taDbl.envelope.size() << "\n";
        for (const auto& e : taDbl.events) std::cerr << "    onset=" << e.onsetFrame << "\n";
    }

    // DSP-03: decay=1.0 produces longer shot than decay=0.4 (not capped at 200ms)
    expect(d2::rendering::shotLengthForDecay(fs, 1.0) > d2::rendering::shotLengthForDecay(fs, 0.4),
           "DSP-03 shotLengthForDecay extends beyond 200ms when decay > 0.4");
}

void testRhythmAndLoop() {
    std::cout << "--- M1/M2: Rhythm Catalog, TIM-01..03, RND-01..08, EXP-03, MIDI ---\n";
    expect(d2::rhythm::calculateLoopFrames(44100, 120000, 2) == 176400, "TIM-01 44.1kHz 120BPM 2bars");
    expect(d2::rhythm::calculateLoopFrames(48000, 120000, 2) == 192000, "TIM-01 48kHz 120BPM 2bars");
    expect(d2::rhythm::calculateLoopFrames(48000, 60000, 8) == 48000LL * 32, "TIM-04 60BPM 8bars = 32s");
    expect(d2::rhythm::wrapDestinationFrame(0, 0, 96, 192000) == 191904, "TIM-02 circular pre-roll wrap");

    const auto bankPath = d2::rhythm::RhythmCatalog::findDefaultBankPath();
    expect(!bankPath.empty(), "CAT-03 default rhythm_bank.json found");
    const auto cat = d2::rhythm::RhythmCatalog::loadFromFile(bankPath);
    for (int bars : {1, 2, 4, 8}) {
        expect(cat.candidatesForBars(bars).size() >= 2, "CAT-03 >=2 unique patterns per bar length");
    }

    // CAT-04: duplicate timing table deduplication
    const std::string dupJson = R"({
      "catalogVersion": "dup-test",
      "patterns": [
        {"id":"a","version":"1","supportedBars":[2],"events":[{"bar":0,"beat":0,"role":"kick","vel":0.9}]},
        {"id":"b","version":"1","supportedBars":[2],"events":[{"bar":0,"beat":0,"role":"kick","vel":0.9}]}
      ]
    })";
    const auto dupCat = d2::rhythm::RhythmCatalog::loadFromJson(dupJson);
    expect(dupCat.patterns().size() == 1, "CAT-04 deduplicates identical timing tables");

    // QA-03: 20x New Rhythm never picks same consecutive timing hash
    std::string prevHash;
    int consecutiveSame = 0;
    for (int i = 0; i < 20; ++i) {
        const auto& p = cat.selectDeterministic(12345, static_cast<std::uint64_t>(i + 1), 2, prevHash);
        if (!prevHash.empty() && p.timingHash == prevHash) ++consecutiveSame;
        prevHash = p.timingHash;
    }
    expect(consecutiveSame == 0, "QA-03 20x New Rhythm produces 0 consecutive duplicate hashes");

    // Build synthetic source & render loop + verify stems sum == loop within 1e-5 (EXP-03)
    const int fs = 48000;
    drum::Signal src(fs * 2, 0.0);
    auto k = makeImpulseDecay(fs, fs / 4, 75.0, 140.0, 0.85)[0];
    auto s = makeImpulseDecay(fs, fs / 4, 380.0, 80.0, 0.80)[0];
    auto h = makeImpulseDecay(fs, fs / 8, 5200.0, 35.0, 0.70)[0];
    std::copy(k.begin(), k.end(), src.begin());
    std::copy(s.begin(), s.end(), src.begin() + fs / 2);
    std::copy(h.begin(), h.end(), src.begin() + fs);

    d2::io::MemorySourceReader r({src}, fs, d2::core::Role::Source);
    const auto idx = d2::analysis::scanSource(r);
    d2::rendering::MacroSettings macros;
    const auto kit = d2::app::buildActiveKit(r, idx, macros, 42, 0);
    expect(kit.filledCount > 0, "M1 active kit filled from source");

    const auto& pat = cat.selectDeterministic(42, 1, 2);
    const auto loop = d2::app::renderDrumulizeLoop(kit, pat, cat.version(), 120000, 2, 42, 1, 0, macros);
    expect(loop.ok && loop.outputFrames == 192000, "M1 DRUMULIZE loop exact 192000 frames");
    expect(loop.peak <= 0.9501, "EXP-01 loop peak <= 0.95");

    double maxSumErr = 0.0;
    for (std::size_t i = 0; i < static_cast<std::size_t>(loop.outputFrames); ++i) {
        double sum = 0.0;
        for (int sIdx = 0; sIdx < d2::app::kKitSlotCount; ++sIdx) {
            sum += loop.stems[static_cast<std::size_t>(sIdx)][0][i];
        }
        maxSumErr = std::max(maxSumErr, std::abs(sum - loop.loopPcm[0][i]));
    }
    expect(maxSumErr < 1e-5, "EXP-03 sum of stems equals loop within 1e-5");

    // EXP-05: Windows filename sanitizer
    expect(d2::app::sanitizeWindowsFileName("CON") == "_CON", "EXP-05 sanitizes reserved CON");
    expect(d2::app::sanitizeWindowsFileName("s1:atk/1*?") == "s1_atk_1__", "EXP-05 sanitizes forbidden chars");

    // Session save/load roundtrip preserving 64-bit seed string
    const auto tmpDir = std::filesystem::temp_directory_path() / "d2_product_tests";
    std::filesystem::create_directories(tmpDir);
    d2::app::SessionFileState st;
    st.rhythmSeed = 18446744073709551610ULL; // > 2^53 precision test!
    st.kitSeed = 9876543210123456789ULL;
    st.rhythmId = pat.id;
    st.bpmMilli = 123500;
    st.bars = 4;
    st.fidelity = 0.65;
    d2::app::saveSessionJson(tmpDir / "ses.json", st);
    const auto loaded = d2::app::loadSessionJson(tmpDir / "ses.json");
    expect(loaded.rhythmSeed == st.rhythmSeed && loaded.kitSeed == st.kitSeed,
           "CLI-05 64-bit seed survives JSON roundtrip losslessly");
    expect(loaded.bpmMilli == 123500 && loaded.bars == 4, "SES-05 session timing roundtrips");

    // EXP-04: MIDI export sanity
    d2::rhythm::exportMidiFile(tmpDir / "pat.mid", pat, 120000, 2);
    expect(std::filesystem::exists(tmpDir / "pat.mid") &&
               std::filesystem::file_size(tmpDir / "pat.mid") > 32,
           "EXP-04 MIDI export creates valid SMF file");
    std::filesystem::remove_all(tmpDir);
}

void testLoopPlaybackEngine() {
    std::cout << "--- SES-06 / TIM-06: Zero-Alloc LoopPlaybackEngine ---\n";
    d2::device::LoopPlaybackEngine eng;
    std::vector<float> aL(256, 0.25f), bL(256, -0.5f);
    std::vector<float> outL(128, 0.0f), outR(128, 0.0f);

    expect(eng.submitLoop(aL.data(), aL.data(), 256, 48000, 1, true), "submit loop A");
    eng.setLooping(true);
    eng.setPlaying(true);
    eng.setMasterGain(1.0f);
    eng.processBlock(outL.data(), outR.data(), 128);
    expect(std::abs(outL[0] - 0.25f) < 1e-6f && eng.activeRevision() == 1, "plays loop A");

    // Submit loop B mid-cycle -> MUST wait until boundary (frame 256) before switching!
    expect(eng.submitLoop(bL.data(), bL.data(), 256, 48000, 2, true), "submit loop B");
    eng.processBlock(outL.data(), outR.data(), 128); // completes loop A [128..256) and swaps at boundary!
    expect(std::abs(outL[0] - 0.25f) < 1e-6f && eng.activeRevision() == 2,
           "TIM-06 finishes A cleanly then swaps to B at loop boundary");
    eng.processBlock(outL.data(), outR.data(), 128);
    expect(std::abs(outL[0] - (-0.5f)) < 1e-6f, "plays loop B after boundary swap");
    eng.reclaim();
}

void testRequestStamp() {
    std::cout << "--- SES-02: RequestStamp publishable ---\n";
    d2::core::RequestStamp cur{d2::core::Mode::Drumulize, 1, 0, 2, 3, 4, 1, 10};
    auto ok = cur;
    auto stale = cur; stale.serial = 9;
    auto wrongRhythm = cur; wrongRhythm.rhythm = 2;
    expect(d2::core::publishable(cur, ok), "accepts matching stamp");
    expect(!d2::core::publishable(cur, stale), "rejects stale serial");
    expect(!d2::core::publishable(cur, wrongRhythm), "rejects mismatched rhythm revision");
}

} // namespace

int main() try {
    testFixes01to05();
    testRhythmAndLoop();
    testLoopPlaybackEngine();
    testRequestStamp();
    std::cout << "product_tests: " << gPassed << " passed, " << gFailed << " failed\n";
    return gFailed == 0 ? 0 : 1;
} catch (const std::exception& e) {
    std::cerr << "UNCAUGHT EXCEPTION: " << e.what() << "\n";
    return 1;
}
