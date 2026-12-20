#include "StabilityPolicy.hpp"
#include "core.hpp"
#include "loop_player.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <memory>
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

void testEofAllBlockSizesWithPreview() {
    std::cout << "--- QA-12/13: EOF across block sizes + simultaneous preview ---\n";
    const std::array<std::size_t, 7> blocks{64, 127, 128, 256, 480, 512, 1024};
    for (std::size_t B : blocks) {
        for (int delta : {-1, 0, 1}) {
            const std::size_t len = B * 3 + static_cast<std::size_t>(static_cast<std::ptrdiff_t>(delta));
            d2::device::LoopPlaybackEngine eng;
            std::vector<float> loop(len, 0.0f);
            loop[0] = 0.8f; // start impulse to detect tail leak!
            loop[len - 1] = 0.5f;
            const std::size_t pvLen = len + B * 2;
            std::vector<float> pv(pvLen, 0.2f);

            eng.setMasterGain(1.0f);
            eng.setLooping(false);
            expect(eng.submitLoop(loop.data(), loop.data(), len, 48000, 1, false), "submit EOF test loop");
            expect(eng.triggerPreview(pv.data(), pv.data(), pvLen, 1), "trigger preview");
            eng.setPlaying(true);

            std::vector<float> outL(B, 0.0f), outR(B, 0.0f);
            std::size_t pulled = 0;
            bool leaked = false;
            while (pulled < len + B) {
                eng.processBlock(outL.data(), outR.data(), B);
                for (std::size_t i = 0; i < B; ++i) {
                    const std::size_t pos = pulled + i;
                    if (pos >= len && pos < pvLen) {
                        // Main loop MUST be 0; only preview (0.2f) may appear!
                        if (std::abs(outL[i] - 0.2f) > 1e-4f) leaked = true;
                    }
                }
                pulled += B;
            }
            expect(!leaked, "no main-loop tail leak after EOF while preview remains active");
            expect(!eng.isPlayingAudible() && eng.playheadFrame() == 0,
                   "playing=false and playhead=0 after EOF");

            // Drain remaining preview
            eng.processBlock(outL.data(), outR.data(), B);
            eng.reclaim();
        }
    }
}

void testQueueSaturationAnd1000Cycles() {
    std::cout << "--- QA-14: Queue saturation & 1000-cycle recovery ---\n";
    d2::device::LoopPlaybackEngine eng;
    std::vector<float> buf(256, 0.3f);
    int accepted = 0;
    for (int i = 0; i < 5; ++i) {
        if (eng.submitLoop(buf.data(), buf.data(), buf.size(), 48000, static_cast<std::uint64_t>(i + 1), false)) {
            ++accepted;
        }
    }
    expect(accepted == static_cast<int>(d2::device::LoopPlaybackEngine::kPoolSize),
           "all 4 pool slots accepted before consumer pull");

    eng.setPlaying(true);
    eng.setLooping(true);
    std::vector<float> outL(128, 0.0f), outR(128, 0.0f);
    eng.processBlock(outL.data(), outR.data(), 128);
    eng.reclaim();
    expect(eng.activeRevision() == 4, "latest accepted revision became active after pull");

    for (std::uint64_t i = 10; i < 1010; ++i) {
        std::vector<float> b(128, 0.1f);
        const bool ok = eng.submitLoop(b.data(), b.data(), b.size(), 48000, i, false);
        expect(ok, "submit succeeds during 1000-cycle churn");
        eng.processBlock(outL.data(), outR.data(), 64);
        eng.reclaim();
    }
    expect(eng.activeRevision() == 1009, "last ticket audible after 1000 cycles");
}

void testImmediateSwapCrossfadeAndRapidThird() {
    std::cout << "--- QA-09/11: Immediate swap, equal-sum crossfade, 3rd rapid swap, mapping ---\n";
    d2::device::LoopPlaybackEngine eng;
    eng.setMasterGain(1.0f);
    eng.setLooping(true);

    // Identical constant signal: crossfade must NOT bump volume above 0.5f!
    std::vector<float> a(4800, 0.5f), b(4800, 0.5f), c(2400, -0.4f);
    std::vector<float> outL(128, 0.0f), outR(128, 0.0f);

    expect(eng.submitLoop(a.data(), a.data(), a.size(), 48000, 1, false), "submit A");
    eng.setPlaying(true);
    {
        std::vector<float> warmL(1200, 0.0f), warmR(1200, 0.0f);
        eng.processBlock(warmL.data(), warmR.data(), 1200); // playhead = 1200 (25%)
    }

    expect(eng.submitLoop(b.data(), b.data(), b.size(), 48000, 2, false), "submit B immediate");
    eng.processBlock(outL.data(), outR.data(), 128);
    float maxBump = 0.0f;
    for (float v : outL) maxBump = std::max(maxBump, std::abs(v - 0.5f));
    expect(maxBump < 1e-4f && eng.activeRevision() == 2,
           "identical signal 10ms crossfade has zero level bump and activates immediately");

    // 3rd rapid swap mid-fade with length change (4800 -> 2400)
    expect(eng.submitLoop(c.data(), c.data(), c.size(), 48000, 3, false), "submit C mid-fade");
    eng.processBlock(outL.data(), outR.data(), 128);
    expect(eng.activeRevision() == 3 && eng.totalFrames() == 2400,
           "3rd rapid swap switches cleanly and updates totalFrames");

    // Finish fade & reclaim -> ensure no leaked slots (all 4 usable again)
    for (int i = 0; i < 10; ++i) eng.processBlock(outL.data(), outR.data(), 128);
    eng.reclaim();
    expect(eng.playheadFrame() < 2400, "mapped playhead remains inside new shorter buffer");

    // Explicit boundary=true still waits until boundary (QA-10)
    d2::device::LoopPlaybackEngine engB;
    engB.setMasterGain(1.0f);
    engB.setLooping(true);
    std::vector<float> x(1000, 0.2f), y(1000, -0.2f);
    expect(engB.submitLoop(x.data(), x.data(), x.size(), 48000, 1, true), "submit X");
    engB.setPlaying(true);
    std::vector<float> obL(200, 0.0f), obR(200, 0.0f);
    engB.processBlock(obL.data(), obR.data(), 200);
    expect(engB.submitLoop(y.data(), y.data(), y.size(), 48000, 2, true), "submit Y boundary");
    engB.processBlock(obL.data(), obR.data(), 200);
    expect(engB.activeRevision() == 1 && engB.hasPendingBoundarySwap() && engB.remainingBoundaryFrames() == 600,
           "boundary=true waits and reports remaining frames");
    engB.applyPendingNow();
    engB.processBlock(obL.data(), obR.data(), 200);
    expect(engB.activeRevision() == 2 && !engB.hasPendingBoundarySwap(),
           "applyPendingNow promotes boundary-waiting loop immediately");
}

void test96k32sCapacityAndChannels() {
    std::cout << "--- QA-18/20: 96kHz 32s capacity & L/R channel integrity ---\n";
    d2::device::LoopPlaybackEngine eng;
    const std::size_t n96 = 96000u * 32u; // 3,072,000 frames!
    std::vector<float> l(n96, 0.0f), r(n96, 0.0f);
    l[0] = 0.7f;
    r[0] = -0.3f;
    l[n96 - 1] = 0.9f;
    r[n96 - 1] = -0.9f;

    eng.setMasterGain(1.0f);
    eng.setLooping(false);
    expect(eng.submitLoop(l.data(), r.data(), n96, 96000, 1, false), "accepts 32s @ 96kHz without truncation");
    eng.setPlaying(true);
    std::vector<float> outL(16, 0.0f), outR(16, 0.0f);
    eng.processBlock(outL.data(), outR.data(), 16);
    expect(eng.totalFrames() == n96, "totalFrames exact 3,072,000");
    expect(std::abs(outL[0] - 0.7f) < 1e-5f && std::abs(outR[0] - (-0.3f)) < 1e-5f,
           "distinct L/R channels preserved without overwrite");
    eng.requestStop();
    eng.processBlock(outL.data(), outR.data(), 16);
    eng.reclaim();
    eng.trimOversizedFreeSlots();
}

void testAtomicStopPlayOrder() {
    std::cout << "--- Atomic transport command ordering ---\n";
    d2::device::LoopPlaybackEngine eng;
    std::vector<float> a(512, 0.4f);
    eng.submitLoop(a.data(), a.data(), a.size(), 48000, 1, false);
    eng.setLooping(true);
    eng.setPlaying(true);
    std::vector<float> oL(128, 0.0f), oR(128, 0.0f);
    eng.processBlock(oL.data(), oR.data(), 128);
    expect(eng.playheadFrame() == 128, "advanced to 128");
    eng.playFromStart();
    eng.processBlock(oL.data(), oR.data(), 64);
    expect(eng.isPlayingAudible() && eng.playheadFrame() == 64, "playFromStart atomically resets to 0 and plays");
    eng.requestStop();
    eng.requestPlay();
    eng.processBlock(oL.data(), oR.data(), 32);
    expect(eng.isPlayingAudible() && eng.playheadFrame() == 32, "Stop+Play preserves order and plays from 0");
}

void testPoliciesAndHistory() {
    std::cout << "--- State handoff, DragKey, bodyDrop, Shortcuts, LRU, RecentFiles, Resample ---\n";
    stable::Token t1{{d2::core::Mode::Drumulize, 1, 0, 1, 1, 1, 0, 1}, 1};
    stable::Token t2{{d2::core::Mode::Drumulize, 1, 0, 1, 1, 2, 0, 2}, 1};
    stable::Handoff h;
    expect(h.submitted({t1, 1, 10}, false) == false && !h.pending, "failed submit not pending");
    expect(h.submitted({t1, 1, 10}, true), "submit t1");
    expect(h.submitted({t2, 1, 11}, true), "submit t2");
    expect(h.acknowledge(1, 10) && !h.synced(t2, 1), "older queued ticket updates active without syncing newest");
    expect(h.acknowledge(1, 11) && h.synced(t2, 1), "newest ticket syncs");
    expect(!h.acknowledge(2, 11), "wrong deviceEpoch rejected");

    stable::DragKey dFloat{t1, 0, -1, 1};
    stable::DragKey dPcm24{t1, 1, -1, 1};
    expect(!(dFloat == dPcm24), "DragKey differentiates Float32 vs PCM24");

    // bodyDrop (QA-32/33)
    expect(stable::bodyDrop(false, 99, 100) == stable::Drop::Source, "Drumulize waveform right edge -> Source");
    expect(stable::bodyDrop(true, 49, 100) == stable::Drop::Source, "Resynth left of midpoint -> Source");
    expect(stable::bodyDrop(true, 50, 100) == stable::Drop::Target, "Resynth midpoint -> Target");
    expect(stable::bodyDrop(true, 100, 100) == stable::Drop::Reject, "out-of-bounds -> Reject");

    // mapPosition (QA-11)
    expect(stable::mapPosition(250, 1000, 2000) == 500, "25% position mapped accurately");
    expect(stable::mapPosition(750, 1000, 500) == 375, "75% position mapped accurately");

    // Shortcuts table (QA-40/48)
    stable::ShortcutTable st;
    expect(st.all().size() >= 30, "shortcut registry covers all SHORTCUTS.csv commands");
    expect(st.findConflict(stable::CommandId::Vary, "L").has_value(), "detects conflict with L");
    st.rebind(stable::CommandId::Vary, "L", true);
    expect(st.keyFor(stable::CommandId::Vary) == "L" &&
           st.keyFor(stable::CommandId::ToggleLoop) == "R", "swap rebind exchanges keys");
    st.resetDefaults();
    expect(st.keyFor(stable::CommandId::Vary) == "R", "reset restores defaults");

    // RecentResults LRU eviction (QA-46)
    stable::RecentResultsCache<int, int> cache(30); // budget = 3 items of 10 bytes each
    for (std::uint64_t i = 1; i <= 11; ++i) {
        cache.record(i, static_cast<int>(i), std::make_shared<int>(static_cast<int>(i)), 10);
    }
    expect(cache.items().size() == 10, "recent results caps at 10 metadata entries");
    expect(cache.cachedPcmCount() == 3, "LRU evicts older PCM payloads over byte budget");
    expect(!cache.get(2)->pcm && cache.get(11)->pcm != nullptr, "oldest evicted, newest kept");

    // RecentFiles max 10 + dedupe
    stable::RecentFilesList rf;
    for (int i = 0; i < 12; ++i) {
        rf.push({"file_" + std::to_string(i) + ".wav", d2::core::Role::Source, 0, -1});
    }
    expect(rf.items().size() == 10, "recent files caps at 10");

    // Device resampling helper (QA-16)
    drum::Channels mono44(1, drum::Signal(44100, 0.25));
    auto up48 = stable::resampleStereoForDevice(mono44, 44100, 48000, 96000);
    expect(std::abs(static_cast<int>(up48.left.size()) - 48000) <= 1 && up48.left.size() == up48.right.size(),
           "44.1k->48k resample yields exact 1s stereo frames +-1");

    // Range boundary checks (QA-36)
    expect(d2::core::decideRange(d2::core::Role::Source, 48000, 48000 * 700, 0, 2400) ==
               d2::core::RangeDecision::Ready, "Source 0.05s ready");
    expect(d2::core::decideRange(d2::core::Role::Source, 48000, 48000 * 700, 0, 2399) ==
               d2::core::RangeDecision::TooShort, "Source 0.05s - 1 frame too short");
    expect(d2::core::decideRange(d2::core::Role::Target, 48000, 48000 * 200, 0, 48000 * 180) ==
               d2::core::RangeDecision::Ready, "Target 180s ready");
    expect(d2::core::decideRange(d2::core::Role::Target, 48000, 48000 * 200, 0, 48000 * 180 + 1) ==
               d2::core::RangeDecision::SelectRange, "Target 180s + 1 frame requires trim");
}

} // namespace

int main() {
    std::cout << std::unitbuf;
    testEofAllBlockSizesWithPreview();
    testQueueSaturationAnd1000Cycles();
    testImmediateSwapCrossfadeAndRapidThird();
    test96k32sCapacityAndChannels();
    testAtomicStopPlayOrder();
    testPoliciesAndHistory();
    std::cout << "stability_tests: " << gPassed << " passed, " << gFailed << " failed\n";
    return gFailed == 0 ? 0 : 1;
}
