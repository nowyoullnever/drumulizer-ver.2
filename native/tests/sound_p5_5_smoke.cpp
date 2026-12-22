#include "analysis.hpp"
#include "app_service.hpp"
#include "core.hpp"
#include "rendering.hpp"
#include "rhythm.hpp"
#include "shot_imprint.hpp"
#include "wav.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numbers>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

namespace fs = std::filesystem;
using namespace d2;

namespace {

constexpr double kPi = std::numbers::pi;

std::uint32_t nextPrng(std::uint32_t& state) noexcept {
    state = state * 1664525u + 1013904223u;
    return state;
}

double prngSigned(std::uint32_t& state) noexcept {
    return (static_cast<double>(nextPrng(state) >> 8) / 16777216.0) * 2.0 - 1.0;
}

void writeTestWav(const fs::path& p, drum::Channels chs, int fsHz = 48000) {
    double peak = 0.0;
    for (const auto& ch : chs) {
        for (double v : ch) peak = std::max(peak, std::abs(v));
    }
    if (peak > 0.95) {
        const double g = 0.95 / peak;
        for (auto& ch : chs) {
            for (double& v : ch) v *= g;
        }
    }
    io::writeWavAtomic(p, chs, fsHz, io::WavFormat::Float32, false);
}

// Add a rich percussive hit at startSec with tunable fundamental freq, bright noise, and decay.
void addPercHit(drum::Channels& chs, int fs, double startSec, double f0, double f1,
                double toneAmp, double noiseAmp, double decayMs, std::uint32_t& rng,
                double stereoSkew = 1.0) {
    const int n = static_cast<int>(chs[0].size());
    const int s0 = static_cast<int>(std::llround(startSec * fs));
    const int dur = static_cast<int>(std::llround(std::max(decayMs * 3.5, 45.0) * fs / 1000.0));
    const double tau = std::max(0.004, decayMs / 1000.0);
    double phase = 0.0;
    double prevN = 0.0;
    for (int i = 0; i < dur && s0 + i < n; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(fs);
        const double env = std::exp(-t / tau);
        const double f = f1 + (f0 - f1) * std::exp(-t / 0.015);
        phase += 2.0 * kPi * f / static_cast<double>(fs);
        const double white = prngSigned(rng);
        const double hp = white - 0.65 * prevN;
        prevN = white;
        const double v = (toneAmp * std::sin(phase) + noiseAmp * hp) * env;
        chs[0][static_cast<std::size_t>(s0 + i)] += v;
        if (chs.size() > 1) chs[1][static_cast<std::size_t>(s0 + i)] += v * stereoSkew;
    }
}

// Parse total tick count to End-of-Track (FF 2F 00) and Note-On count in a Format 0 SMF.
bool inspectSmf0(const fs::path& path, std::uint32_t& outEotTick, std::size_t& outNoteOns) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::vector<std::uint8_t> d((std::istreambuf_iterator<char>(in)), {});
    if (d.size() < 22) return false;
    if (d[0] != 'M' || d[1] != 'T' || d[2] != 'h' || d[3] != 'd') return false;
    std::size_t pos = 14;
    if (pos + 8 > d.size() || d[pos] != 'M' || d[pos + 1] != 'T' || d[pos + 2] != 'r' || d[pos + 3] != 'k') {
        return false;
    }
    const std::uint32_t trkLen = (static_cast<std::uint32_t>(d[pos + 4]) << 24) |
                                 (static_cast<std::uint32_t>(d[pos + 5]) << 16) |
                                 (static_cast<std::uint32_t>(d[pos + 6]) << 8) |
                                 static_cast<std::uint32_t>(d[pos + 7]);
    pos += 8;
    const std::size_t end = std::min(d.size(), pos + trkLen);
    std::uint32_t tick = 0;
    outNoteOns = 0;
    bool foundEot = false;

    auto readVlq = [&]() -> std::uint32_t {
        std::uint32_t v = 0;
        while (pos < end) {
            const std::uint8_t b = d[pos++];
            v = (v << 7) | (b & 0x7Fu);
            if ((b & 0x80u) == 0) break;
        }
        return v;
    };

    while (pos < end) {
        tick += readVlq();
        if (pos >= end) break;
        const std::uint8_t status = d[pos++];
        if (status == 0xFF) {
            if (pos >= end) break;
            const std::uint8_t meta = d[pos++];
            const std::uint32_t len = readVlq();
            if (meta == 0x2F && len == 0) {
                outEotTick = tick;
                foundEot = true;
                break;
            }
            pos += len;
        } else if ((status & 0xF0u) == 0x90u) {
            if (pos + 2 > end) break;
            const std::uint8_t vel = d[pos + 1];
            if (vel > 0) ++outNoteOns;
            pos += 2;
        } else if ((status & 0xF0u) == 0x80u || (status & 0xF0u) == 0xB0u || (status & 0xF0u) == 0xE0u) {
            pos += 2;
        } else if ((status & 0xF0u) == 0xC0u || (status & 0xF0u) == 0xD0u) {
            pos += 1;
        } else {
            return false;
        }
    }
    return foundEot;
}

fs::path findBank() {
    auto p = rhythm::RhythmCatalog::findDefaultBankPath();
    if (!p.empty()) return p;
    for (const auto& cand : {fs::path("resources/rhythm_bank.json"),
                             fs::path("../resources/rhythm_bank.json"),
                             fs::path("../../resources/rhythm_bank.json")}) {
        if (fs::exists(cand)) return cand;
    }
    return {};
}

bool fail(const char* bundle, const std::string& msg) {
    std::cerr << "[FAIL] " << bundle << ": " << msg << "\n";
    return false;
}

// ============================================================================
// Bundle A: Reproducibility, Independent Kick Low Donor, Active Imprint Dedup, Transfer Surface
// ============================================================================
bool testBundleA(const fs::path& tmpDir, const rhythm::RhythmCatalog& catalog) {
    constexpr int fsHz = 48000;
    std::uint32_t rng = 12345u;

    // Rich 5s source with distinct kicks (including a deep 60Hz kick and a thin mid-only kick),
    // snares, hats, and textures.
    drum::Channels src(2, drum::Signal(static_cast<std::size_t>(fsHz * 5), 0.0));
    addPercHit(src, fsHz, 0.20, 120.0, 58.0, 0.85, 0.08, 120.0, rng);  // deep low kick
    addPercHit(src, fsHz, 0.70, 95.0, 52.0, 0.82, 0.05, 130.0, rng);   // deep low kick 2
    addPercHit(src, fsHz, 1.20, 420.0, 260.0, 0.65, 0.35, 85.0, rng);  // snare 1
    addPercHit(src, fsHz, 1.70, 520.0, 310.0, 0.55, 0.45, 75.0, rng);  // snare 2
    addPercHit(src, fsHz, 2.20, 4500.0, 3800.0, 0.15, 0.75, 35.0, rng); // hat 1
    addPercHit(src, fsHz, 2.70, 6500.0, 5200.0, 0.10, 0.72, 42.0, rng); // hat 2
    addPercHit(src, fsHz, 3.20, 2100.0, 1400.0, 0.35, 0.55, 140.0, rng); // texture 1
    addPercHit(src, fsHz, 3.80, 1800.0, 950.0, 0.40, 0.50, 160.0, rng);  // texture 2
    addPercHit(src, fsHz, 4.30, 880.0, 320.0, 0.55, 0.40, 95.0, rng);   // mid-only hit (no <180Hz!)

    const fs::path srcPath = tmpDir / "bundle_a_src.wav";
    writeTestWav(srcPath, src, fsHz);
    const io::WavSourceReader reader(srcPath, core::Role::Source);
    rendering::MacroSettings macros;
    const rendering::ImprintSettings impV2{rendering::ImprintVersion::ImprintV2, 0.45};

    // A1: Sensitivity 55 -> 15 on reused PreparationService MUST match fresh Sensitivity 15!
    app::PreparationService prepOrder;
    (void)prepOrder.scan(reader, {12, 55.0, analysis::SelectionVersion::MultiV2});
    const auto idxFrom55 = prepOrder.scan(reader, {12, 15.0, analysis::SelectionVersion::MultiV2});

    app::PreparationService prepFresh;
    const auto idxFresh15 = prepFresh.scan(reader, {12, 15.0, analysis::SelectionVersion::MultiV2});

    if (idxFrom55->candidatePoolFingerprint != idxFresh15->candidatePoolFingerprint) {
        return fail("A1", "Sensitivity 55->15 candidatePoolFingerprint differs from fresh 15");
    }
    auto kitFrom55 = app::buildActiveKit(reader, *idxFrom55, macros, 42, 0, nullptr, false, {}, {},
                                         nullptr, &prepOrder, rendering::AssemblyVersion::LayersV1,
                                         {}, {}, rendering::ShapeVersion::ShapeV1, false, impV2);
    auto kitFresh15 = app::buildActiveKit(reader, *idxFresh15, macros, 42, 0, nullptr, false, {}, {},
                                          nullptr, &prepFresh, rendering::AssemblyVersion::LayersV1,
                                          {}, {}, rendering::ShapeVersion::ShapeV1, false, impV2);
    for (int s = 0; s < app::kKitSlotCount; ++s) {
        const auto& a = kitFrom55.slots[static_cast<std::size_t>(s)];
        const auto& b = kitFresh15.slots[static_cast<std::size_t>(s)];
        if (a.plan.planId != b.plan.planId) return fail("A1", "planId mismatch after sensitivity 55->15");
        if ((a.shot == nullptr) != (b.shot == nullptr)) return fail("A1", "shot null mismatch");
        if (a.shot && a.shot->pcm != b.shot->pcm) return fail("A1", "PCM mismatch after sensitivity 55->15");
    }

    // A2: Kick lacking ONLY low (<180Hz) gets independent lowDonor; omitted when bodyLocked!
    {
        const auto idxFull = prepFresh.scan(reader, {12, 50.0, analysis::SelectionVersion::MultiV2});
        // Pick a thin mid/high candidate (rich above 180Hz, lacking <180Hz) as Kick shot to test low-only recovery!
        const analysis::CandidateEntry* thinCand = nullptr;
        for (const auto& c : idxFull->candidates) {
            if (c.componentKind == analysis::ComponentKind::Raw && c.sourceFeatures.hasDetailedFeatures &&
                c.sourceFeatures.bandShare[0] < 0.05f && c.sourceFeatures.observedMs >= 45.0f) {
                thinCand = &c;
                break;
            }
        }
        if (!thinCand) return fail("A2", "Could not locate thin candidate in test source");

        rendering::ShotPlan thinPlan;
        thinPlan.bodyId = thinCand->id;
        thinPlan.assemblyVersion = std::string(rendering::kAssemblySingle);
        thinPlan.roleIndex = 0; // Kick
        thinPlan.bodyLocked = false;
        thinPlan.planId = rendering::computePlanId(idxFull->contentFingerprint, idxFull->firstSourceFrame,
                                                   idxFull->endSourceFrame, idxFull->engineHz, thinPlan);
        auto preShot = prepFresh.prepareAssembled(reader, *idxFull, thinPlan, macros, nullptr, 0, {},
                                                  rendering::ShapeVersion::ShapeV1, rendering::ImprintSettings{});
        const auto commonEnv = rendering::computeCommonKitEnvelope(reader, *idxFull, idxFull->baseScan.get());
        const auto kickGoal = rendering::computeRoleGapGoal(reader, *idxFull, 0, idxFull->baseScan.get());

        const auto impPlan = rendering::planShotImprint(reader, *idxFull, *preShot, thinPlan, &commonEnv,
                                                        &kickGoal, idxFull->baseScan.get(), std::nullopt,
                                                        nullptr, rendering::ImprintVersion::ImprintV2);
        if (!impPlan.lowDonor.has_value()) {
            return fail("A2", "Expected independent lowDonor for thin Kick, got none (reason=" +
                                  impPlan.lowOmittedReason + ")");
        }
        const auto applied = rendering::applyShotImprint(reader, *preShot, thinPlan, impPlan, impV2,
                                                         &commonEnv, &kickGoal, true);
        if (!applied.imprintReport.lowFillApplied || applied.imprintReport.lowAfter <= applied.imprintReport.lowBefore) {
            return fail("A2", "Low fill did not improve Kick low energy");
        }

        // Body-locked MUST omit lowDonor!
        thinPlan.bodyLocked = true;
        const auto lockedPlan = rendering::planShotImprint(reader, *idxFull, *preShot, thinPlan, &commonEnv,
                                                           &kickGoal, idxFull->baseScan.get(), std::nullopt,
                                                           nullptr, rendering::ImprintVersion::ImprintV2);
        if (lockedPlan.lowDonor.has_value() || lockedPlan.lowOmittedReason != "body_locked") {
            return fail("A2", "Expected body_locked to omit lowDonor");
        }
    }

    // A3: Imprint=0 bypass & active-Imprint pre-P5 dedup!
    {
        const auto idxFull = prepFresh.scan(reader, {12, 50.0, analysis::SelectionVersion::MultiV2});
        const auto& c0 = idxFull->candidates.front();
        rendering::ShotPlan sp;
        sp.bodyId = c0.id;
        sp.assemblyVersion = std::string(rendering::kAssemblySingle);
        sp.roleIndex = 0;
        sp.planId = rendering::computePlanId(idxFull->contentFingerprint, idxFull->firstSourceFrame,
                                             idxFull->endSourceFrame, idxFull->engineHz, sp);
        auto sOff = prepFresh.prepareAssembled(reader, *idxFull, sp, macros, nullptr, 0, {},
                                               rendering::ShapeVersion::ShapeV1,
                                               {rendering::ImprintVersion::OffV0, 0.0});
        auto sZero = prepFresh.prepareAssembled(reader, *idxFull, sp, macros, nullptr, 0, {},
                                                rendering::ShapeVersion::ShapeV1,
                                                {rendering::ImprintVersion::ImprintV2, 0.0});
        if (sOff->pcm != sZero->pcm) return fail("A3", "Imprint=0 did not bypass cleanly");

        // Create source with exact level-scaled duplicate hits (1.0x and 0.45x of identical kick waveform!)
        drum::Channels dupSrc(2, drum::Signal(static_cast<std::size_t>(fsHz * 2), 0.0));
        std::uint32_t r1 = 999u, r2 = 999u;
        addPercHit(dupSrc, fsHz, 0.20, 110.0, 55.0, 0.90, 0.05, 110.0, r1);
        addPercHit(dupSrc, fsHz, 1.00, 110.0, 55.0, 0.90 * 0.45, 0.05 * 0.45, 110.0, r2);
        const fs::path dupPath = tmpDir / "bundle_a_dup.wav";
        writeTestWav(dupPath, dupSrc, fsHz);
        const io::WavSourceReader dupReader(dupPath, core::Role::Source);
        app::PreparationService dupPrep;
        const auto dupIdx = dupPrep.scan(dupReader, {4, 50.0, analysis::SelectionVersion::MultiV2});
        auto dupKit = app::buildActiveKit(dupReader, *dupIdx, macros, 42, 0, nullptr, false, {}, {},
                                          nullptr, &dupPrep, rendering::AssemblyVersion::SingleV0, {}, {},
                                          rendering::ShapeVersion::ShapeV1, false, impV2);
        // Inject the level-only duplicate explicitly as a RelatedBody take and verify prepareLoopTakes drops it even with Imprint active!
        if (dupIdx->candidates.size() >= 2 && dupKit.slots[0].filled) {
            const std::string otherId = (dupIdx->candidates[0].id == dupKit.slots[0].candidateId)
                                            ? dupIdx->candidates[1].id
                                            : dupIdx->candidates[0].id;
            app::Take fakeDup;
            fakeDup.id = "kick_02";
            fakeDup.kind = app::TakeKind::RelatedBody;
            fakeDup.plan.bodyId = otherId;
            fakeDup.plan.assemblyVersion = std::string(rendering::kAssemblySingle);
            fakeDup.plan.roleIndex = 0;
            fakeDup.plan.planId = rendering::computePlanId(dupIdx->contentFingerprint, dupIdx->firstSourceFrame,
                                                           dupIdx->endSourceFrame, dupIdx->engineHz, fakeDup.plan);
            fakeDup.distance = 0.05;
            fakeDup.affinity = 0.9;
            dupKit.slots[0].takes.push_back(fakeDup);
            const auto& pat = catalog.selectDeterministic(42, 1, 2);
            app::prepareLoopTakes(dupReader, *dupIdx, dupKit, pat, 120000, 2, macros, 42, 0.8,
                                  rendering::VariationVersion::TakesV2, rendering::AssemblyVersion::SingleV0,
                                  rendering::ShapeVersion::ShapeV1, &dupPrep, nullptr, nullptr, true, {}, impV2);
            for (std::size_t ti = 1; ti < dupKit.slots[0].takes.size(); ++ti) {
                if (dupKit.slots[0].takes[ti].plan.bodyId == otherId && dupKit.slots[0].takes[ti].shot) {
                    return fail("A3", "Level-only duplicate was NOT rejected when Imprint was active");
                }
            }
        }
    }

    // A4: Transfer low-Variety (V=0.20) uses surface variant within tolerance; Fidelity=1 keeps original!
    {
        const auto idxFull = prepFresh.scan(reader, {12, 50.0, analysis::SelectionVersion::MultiV2});
        // Build a TARGET with 4 identical repeated hits so the same best Body repeats!
        drum::Channels tgt(2, drum::Signal(static_cast<std::size_t>(fsHz * 2), 0.0));
        for (int k = 0; k < 4; ++k) {
            std::uint32_t tr = 777u;
            addPercHit(tgt, fsHz, 0.10 + k * 0.40, 120.0, 58.0, 0.85, 0.08, 120.0, tr);
        }
        const fs::path tgtPath = tmpDir / "bundle_a_tgt.wav";
        writeTestWav(tgtPath, tgt, fsHz);
        const io::WavSourceReader tgtReader(tgtPath, core::Role::Target);
        const auto ta = prepFresh.target(tgtReader);

        std::vector<rendering::SourceMaterial> pool;
        for (const auto& c : idxFull->candidates) {
            if (c.componentKind != analysis::ComponentKind::Raw) continue;
            pool.push_back(prepFresh.material(reader, *idxFull, c, macros, nullptr,
                                              rendering::AssemblyVersion::LayersV1,
                                              rendering::ShapeVersion::ShapeV1, impV2));
        }
        auto surfProv = prepFresh.makeTransferSurfaceProvider(reader, *idxFull, macros, nullptr,
                                                              rendering::AssemblyVersion::LayersV1,
                                                              rendering::ShapeVersion::ShapeV1, impV2);

        const auto resLowVar = rendering::renderResynth(*ta, pool, fsHz, 0.0, macros, nullptr, 0.25, 42, surfProv);
        if (!resLowVar.ok || resLowVar.placements.size() < 2) {
            return fail("A4", "Transfer low-variety render failed or too few events");
        }
        bool usedSameBodySurface = false;
        for (const auto& pl : resLowVar.placements) {
            if (pl.chosenCandidateId == pl.bestCandidateId && !pl.chosenPlanId.empty() &&
                !pl.bestPlanId.empty() && pl.chosenPlanId != pl.bestPlanId) {
                usedSameBodySurface = true;
            }
            if (pl.chosenCandidateId != pl.bestCandidateId) {
                return fail("A4", "Low Variety <= 0.25 switched to a different Body!");
            }
        }
        if (!usedSameBodySurface) {
            return fail("A4", "Low Variety in Transfer did not use any same-Body surface variant");
        }

        const auto resFid1 = rendering::renderResynth(*ta, pool, fsHz, 1.0, macros, nullptr, 0.80, 42, surfProv);
        for (const auto& pl : resFid1.placements) {
            if (pl.chosenCandidateId != pl.bestCandidateId || pl.chosenPlanId != pl.bestPlanId) {
                return fail("A4", "Fidelity=1 did not preserve exact original best shot");
            }
        }
    }

    std::cout << "[PASS] Bundle A (Repro, Independent Kick Low, Active Imprint Dedup, Transfer Surface)\n";
    return true;
}

// ============================================================================
// Bundle B: Overlapping Residual, Level-Only Duplicate, Single Candidate & Silence
// ============================================================================
bool testBundleB(const fs::path& tmpDir) {
    constexpr int fsHz = 48000;
    std::uint32_t rng = 54321u;

    // B1/B2a: Strong sustained harmonic (220 + 440 Hz) + weak short high-frequency friction burst!
    {
        const int n = fsHz / 2; // 500ms window
        drum::Channels win(2, drum::Signal(static_cast<std::size_t>(n), 0.0));
        const int hit = fsHz / 5; // 200ms
        const int burstLen = static_cast<int>(std::llround(0.035 * fsHz)); // 35ms short friction burst
        double prevN = 0.0;
        for (int i = 0; i < n; ++i) {
            const double t = static_cast<double>(i) / static_cast<double>(fsHz);
            const double sustain = 0.45 * std::sin(2.0 * kPi * 220.0 * t) +
                                   0.20 * std::sin(2.0 * kPi * 440.0 * t);
            double fric = 0.0;
            if (i >= hit && i < hit + burstLen) {
                const double u = static_cast<double>(i - hit) / static_cast<double>(burstLen);
                const double env = std::sin(kPi * u) * std::exp(-u * 2.2);
                const double w = prngSigned(rng);
                const double hp = w - 0.85 * prevN;
                prevN = w;
                fric = 0.08 * hp * env;
            }
            win[0][static_cast<std::size_t>(i)] = sustain + fric;
            win[1][static_cast<std::size_t>(i)] = sustain + fric;
        }
        const auto res = analysis::extractResidualWindow(win, fsHz, hit, n);
        if (!res.valid) {
            return fail("B", "extractResidualWindow failed on sustain+friction test: " + res.rejectReason);
        }
        if (res.highRatioAfter <= res.highRatioBefore + 0.05) {
            return fail("B", "Residual extraction did not increase high-frequency ratio");
        }
    }

    // B2b: Level-only duplicate of identical source NOT counted as a separate Body in planSlotTakes!
    {
        drum::Channels dup(2, drum::Signal(static_cast<std::size_t>(fsHz * 2), 0.0));
        std::uint32_t r1 = 333u, r2 = 333u;
        addPercHit(dup, fsHz, 0.25, 130.0, 58.0, 0.85, 0.10, 100.0, r1);
        addPercHit(dup, fsHz, 1.15, 130.0, 58.0, 0.85 * 0.40, 0.10 * 0.40, 100.0, r2);
        const fs::path p = tmpDir / "bundle_b_dup.wav";
        writeTestWav(p, dup, fsHz);
        const io::WavSourceReader reader(p, core::Role::Source);
        app::PreparationService prep;
        const auto idx = prep.scan(reader, {4, 50.0, analysis::SelectionVersion::MultiV2});
        rendering::MacroSettings macros;
        auto kit = app::buildActiveKit(reader, *idx, macros, 42, 0, nullptr, false, {}, {}, nullptr,
                                       &prep, rendering::AssemblyVersion::SingleV0, {}, {},
                                       rendering::ShapeVersion::ShapeV1, false,
                                       {rendering::ImprintVersion::OffV0, 0.0});
        // Check that after take planning/preparation, no RelatedBody take exists for a level-only duplicate
        const auto bankPath = findBank();
        const auto catalog = rhythm::RhythmCatalog::loadFromFile(bankPath);
        const auto& pat = catalog.selectDeterministic(42, 1, 2);
        app::prepareLoopTakes(reader, *idx, kit, pat, 120000, 2, macros, 42, 1.0,
                              rendering::VariationVersion::TakesV2, rendering::AssemblyVersion::SingleV0,
                              rendering::ShapeVersion::ShapeV1, &prep);
        int relatedCount = 0;
        for (const auto& t : kit.slots[0].takes) {
            if (t.kind == app::TakeKind::RelatedBody) ++relatedCount;
        }
        if (relatedCount > 0) {
            return fail("B", "Level-only duplicate was counted as a RelatedBody take!");
        }
    }

    // B3: Single candidate & silence produce ZERO fake materials!
    {
        drum::Channels silent(2, drum::Signal(static_cast<std::size_t>(fsHz), 0.0));
        const fs::path silPath = tmpDir / "bundle_b_sil.wav";
        writeTestWav(silPath, silent, fsHz);
        const io::WavSourceReader silReader(silPath, core::Role::Source);
        const auto silIdx = analysis::scanSource(silReader, {4, 50.0, analysis::SelectionVersion::MultiV2});
        if (!silIdx.silent || !silIdx.candidates.empty()) {
            return fail("B", "Silence created fake candidates");
        }

        drum::Channels single(2, drum::Signal(static_cast<std::size_t>(fsHz), 0.0));
        std::uint32_t r3 = 444u;
        addPercHit(single, fsHz, 0.25, 110.0, 55.0, 0.85, 0.0, 12.0, r3);
        const fs::path sinPath = tmpDir / "bundle_b_single.wav";
        writeTestWav(sinPath, single, fsHz);
        const io::WavSourceReader sinReader(sinPath, core::Role::Source);
        app::PreparationService sinPrep;
        const auto sinIdx = sinPrep.scan(sinReader, {4, 50.0, analysis::SelectionVersion::MultiV2});
        int distinctBodies = 0;
        std::vector<const analysis::CandidateEntry*> reps;
        for (const auto& c : sinIdx->candidates) {
            if (c.componentKind != analysis::ComponentKind::Raw) continue;
            bool dup = false;
            for (const auto* r : reps) {
                if (std::abs(c.impactFrame - r->impactFrame) < fsHz / 10) { dup = true; break; }
            }
            if (!dup) { reps.push_back(&c); ++distinctBodies; }
        }
        if (distinctBodies != 1) {
            return fail("B", "Single hit source expected 1 Body candidate, got " + std::to_string(distinctBodies));
        }
        rendering::MacroSettings sinMacros;
        auto sinKit = app::buildActiveKit(sinReader, *sinIdx, sinMacros, 42, 0, nullptr, false, {}, {},
                                          nullptr, &sinPrep, rendering::AssemblyVersion::LayersV1, {}, {},
                                          rendering::ShapeVersion::ShapeV1, false, {});
        const auto bankPath = findBank();
        const auto catalog = rhythm::RhythmCatalog::loadFromFile(bankPath);
        const auto& pat = catalog.selectDeterministic(42, 1, 2);
        app::prepareLoopTakes(sinReader, *sinIdx, sinKit, pat, 120000, 2, sinMacros, 42, 1.0,
                              rendering::VariationVersion::TakesV2, rendering::AssemblyVersion::LayersV1,
                              rendering::ShapeVersion::ShapeV1, &sinPrep);
        for (const auto& sl : sinKit.slots) {
            for (const auto& t : sl.takes) {
                if (t.kind == app::TakeKind::RelatedBody) {
                    return fail("B", "Single hit source fabricated a RelatedBody take!");
                }
            }
        }
    }

    std::cout << "[PASS] Bundle B (Residual Extraction, Level-Dup Rejection, Silence & Single Guard)\n";
    return true;
}

// ============================================================================
// Bundle C: Variety=0 Primary-Only, V=50% Target Shares (2/8 Kick, 8/16 Hat), Locks & Determinism
// ============================================================================
bool testBundleC(const fs::path& tmpDir, const rhythm::RhythmCatalog& catalog) {
    constexpr int fsHz = 48000;
    std::uint32_t rng = 88888u;

    // Build a 10-second source containing 5 genuinely distinct kicks, 5 snares, 6 distinct hats, 4 textures.
    drum::Channels src(2, drum::Signal(static_cast<std::size_t>(fsHz * 10), 0.0));
    // 5 genuinely distinct kicks (varying sub/low-mid balance, click noise, and decay)
    addPercHit(src, fsHz, 0.20, 110.0, 48.0, 0.90, 0.02, 180.0, rng);  // deep 808 sub
    addPercHit(src, fsHz, 0.70, 230.0, 66.0, 0.72, 0.22, 85.0, rng);   // punchy acoustic + click
    addPercHit(src, fsHz, 1.20, 150.0, 72.0, 0.84, 0.08, 42.0, rng);   // tight dry thump
    addPercHit(src, fsHz, 1.70, 260.0, 108.0, 0.78, 0.14, 115.0, rng); // woody low-mid knock
    addPercHit(src, fsHz, 2.20, 175.0, 58.0, 0.65, 0.34, 135.0, rng);  // gritty noisy punch
    for (int k = 0; k < 5; ++k) {
        addPercHit(src, fsHz, 2.80 + k * 0.45, 320.0 + k * 85.0, 190.0 + k * 45.0,
                   0.60 - k * 0.06, 0.30 + k * 0.09, 55.0 + k * 24.0, rng);
    }
    // 6 genuinely distinct hats (short click, closed hat, airy brush, mid-bright shaker, semi-open, crisp tick)
    addPercHit(src, fsHz, 5.20, 3200.0, 2400.0, 0.25, 0.65, 18.0, rng);
    addPercHit(src, fsHz, 5.65, 6800.0, 5600.0, 0.05, 0.78, 28.0, rng);
    addPercHit(src, fsHz, 6.10, 4800.0, 3900.0, 0.14, 0.70, 75.0, rng);
    addPercHit(src, fsHz, 6.55, 8500.0, 7200.0, 0.04, 0.80, 14.0, rng);
    addPercHit(src, fsHz, 7.00, 2600.0, 1900.0, 0.30, 0.58, 52.0, rng);
    addPercHit(src, fsHz, 7.45, 5500.0, 4400.0, 0.10, 0.74, 110.0, rng);
    for (int k = 0; k < 4; ++k) {
        addPercHit(src, fsHz, 8.00 + k * 0.48, 1200.0 + k * 420.0, 700.0 + k * 250.0,
                   0.38, 0.48, 115.0 + k * 30.0, rng);
    }

    const fs::path srcPath = tmpDir / "bundle_c_src.wav";
    writeTestWav(srcPath, src, fsHz);
    const io::WavSourceReader reader(srcPath, core::Role::Source);
    app::PreparationService prep;
    const auto idx = prep.scan(reader, {12, 50.0, analysis::SelectionVersion::MultiV2});

    rendering::MacroSettings macros;
    const rendering::ImprintSettings impOff{rendering::ImprintVersion::OffV0, 0.0};
    auto kit = app::buildActiveKit(reader, *idx, macros, 42, 0, nullptr, false, {}, {}, nullptr,
                                   &prep, rendering::AssemblyVersion::LayersV1, {}, {},
                                   rendering::ShapeVersion::ShapeV1, false, impOff);

    // Construct an exact fixed 2-bar ResolvedSequence with 8 Kick hits and 16 Hat hits!
    rhythm::ResolvedSequence seq;
    seq.bars = 2;
    seq.endTick = 2 * rhythm::kTicksPerBar;
    seq.sequenceVersion = std::string(rhythm::kSequencePhrase);
    seq.basePatternId = "test-c-8k-16h";
    for (int i = 0; i < 8; ++i) {
        seq.events.push_back({i * rhythm::kTicksPerQuarter, rhythm::SlotRole::Kick,
                              (i % 4 == 0) ? 0.95 : 0.75, static_cast<std::uint32_t>(i)});
    }
    for (int i = 0; i < 16; ++i) {
        seq.events.push_back({i * (rhythm::kTicksPerQuarter / 2), rhythm::SlotRole::Hat,
                              (i % 2 == 0) ? 0.70 : 0.45, static_cast<std::uint32_t>(i)});
    }
    std::sort(seq.events.begin(), seq.events.end(), [](const auto& a, const auto& b) {
        if (a.tick != b.tick) return a.tick < b.tick;
        return static_cast<int>(a.role) < static_cast<int>(b.role);
    });
    seq.structureHash = rhythm::computeSequenceStructureHash(seq.events, seq.bars, seq.endTick);
    seq.contentHash = rhythm::computeSequenceContentHash(seq);

    const auto& pat = catalog.selectDeterministic(42, 1, 2);

    // C1a: V=0 -> Primary only & toneAmount == 0!
    {
        auto kitV0 = kit;
        app::prepareLoopTakes(reader, *idx, kitV0, pat, 120000, 2, macros, 42, 0.0,
                              rendering::VariationVersion::TakesV2, rendering::AssemblyVersion::LayersV1,
                              rendering::ShapeVersion::ShapeV1, &prep, nullptr, nullptr, false, {}, impOff, &seq);
        const auto loopV0 = app::renderDrumulizeLoop(kitV0, pat, catalog.version(), 120000, 2, 42, 1, 0,
                                                     macros, nullptr, 0.0, rendering::VariationVersion::TakesV2,
                                                     nullptr, {}, &seq, false);
        for (const auto& hc : loopV0.hitChoices) {
            if (hc.takeId.find("_01") == std::string::npos || std::abs(hc.toneAmount) > 1e-9) {
                return fail("C1", "V=0 did not stay Primary-only with toneAmount=0");
            }
        }
    }

    // C1b: V=50% -> Kick uses 2/8 different Bodies, Hat uses 8/16 different Bodies!
    auto kitV50 = kit;
    app::prepareLoopTakes(reader, *idx, kitV50, pat, 120000, 2, macros, 42, 0.50,
                          rendering::VariationVersion::TakesV2, rendering::AssemblyVersion::LayersV1,
                          rendering::ShapeVersion::ShapeV1, &prep, nullptr, nullptr, false, {}, impOff, &seq);
    const auto loopA = app::renderDrumulizeLoop(kitV50, pat, catalog.version(), 120000, 2, 42, 1, 0,
                                                macros, nullptr, 0.50, rendering::VariationVersion::TakesV2,
                                                nullptr, {}, &seq, false);
    const auto loopB = app::renderDrumulizeLoop(kitV50, pat, catalog.version(), 120000, 2, 42, 1, 0,
                                                macros, nullptr, 0.50, rendering::VariationVersion::TakesV2,
                                                nullptr, {}, &seq, false);

    // Determinism check
    if (loopA.hitChoices.size() != loopB.hitChoices.size()) return fail("C1", "Non-deterministic hit count");
    for (std::size_t i = 0; i < loopA.hitChoices.size(); ++i) {
        if (loopA.hitChoices[i].takeId != loopB.hitChoices[i].takeId ||
            loopA.hitChoices[i].planId != loopB.hitChoices[i].planId) {
            return fail("C1", "Non-deterministic selection sequence for identical input & seed");
        }
    }

    int kickDiffBody = 0, hatDiffBody = 0;
    const std::string kickPrimBody = kitV50.slots[0].plan.bodyId;
    const std::string hatPrimBody = kitV50.slots[2].plan.bodyId;
    for (const auto& hc : loopA.hitChoices) {
        const auto& sl = kitV50.slots[static_cast<std::size_t>(hc.role)];
        std::string chosenBody = sl.plan.bodyId;
        for (const auto& t : sl.takes) {
            if (t.id == hc.takeId) { chosenBody = t.plan.bodyId; break; }
        }
        if (hc.role == rhythm::SlotRole::Kick && chosenBody != kickPrimBody) ++kickDiffBody;
        if (hc.role == rhythm::SlotRole::Hat && chosenBody != hatPrimBody) ++hatDiffBody;
    }
    if (kickDiffBody != 2) {
        return fail("C1", "Expected 2/8 Kick hits with different Body at V=50%, got " + std::to_string(kickDiffBody));
    }
    if (hatDiffBody != 8) {
        return fail("C1", "Expected 8/16 Hat hits with different Body at V=50%, got " + std::to_string(hatDiffBody));
    }

    // C2: Lock Attack + Body preserves Body & Attack layer verbatim and leaves other roles untouched!
    {
        auto lockKit = kit;
        lockKit.slots[1].attackLocked = true;
        lockKit.slots[1].bodyLocked = true;
        lockKit.slots[1].plan.attackLocked = true;
        lockKit.slots[1].plan.bodyLocked = true;
        const auto origBody = lockKit.slots[1].plan.layers[0];
        const auto origAtk = lockKit.slots[1].plan.layers[1];
        const auto origKickId = lockKit.slots[0].plan.planId;
        const auto origHatId = lockKit.slots[2].plan.planId;
        const auto origTexId = lockKit.slots[3].plan.planId;

        core::ErrorCode ec = core::ErrorCode::Ok;
        std::string reason;
        (void)app::replaceSlotSurface(reader, *idx, macros, 42, rhythm::SlotRole::Snare, lockKit,
                                      ec, reason, &prep, nullptr, rendering::ShapeVersion::ShapeV1, impOff, true);
        if (lockKit.slots[1].plan.layers[0] != origBody || lockKit.slots[1].plan.layers[1] != origAtk) {
            return fail("C2", "Lock Attack + Body failed to preserve Body & Attack layer verbatim");
        }
        if (lockKit.slots[0].plan.planId != origKickId || lockKit.slots[2].plan.planId != origHatId ||
            lockKit.slots[3].plan.planId != origTexId) {
            return fail("C2", "Slot surface replace mutated other roles");
        }
    }

    std::cout << "[PASS] Bundle C (V=0 Primary, V=50% 2/8 Kick & 8/16 Hat, Attack+Body Lock, Determinism)\n";
    return true;
}

// ============================================================================
// Bundle D: 8/16-Bar Long-Form Sequencing, 60BPM/48kHz/16b = 3,072,000 & MIDI 30,720, Legacy Compat
// ============================================================================
bool testBundleD(const fs::path& tmpDir, const rhythm::RhythmCatalog& catalog) {
    const auto& pat = catalog.selectDeterministic(42, 1, 16);

    // D1/D2: 8-bar has 2 distinct sections
    const auto seq8 = rhythm::resolveSequence(catalog, pat, 8, 42, 1, rhythm::SequenceVersion::PhraseV1);
    if (seq8.sections.size() != 2 || seq8.sections[0].structureHash == seq8.sections[1].structureHash) {
        return fail("D", "8-bar sequence did not produce 2 structurally distinct sections");
    }

    // D1/D2: 16-bar has 4 sections, >= 3 distinct structures, NO adjacent duplicates!
    const auto seq16 = rhythm::resolveSequence(catalog, pat, 16, 42, 1, rhythm::SequenceVersion::PhraseV1);
    if (seq16.sections.size() != 4) return fail("D", "16-bar sequence did not produce 4 sections");
    std::set<std::string> uniqStruct;
    for (std::size_t i = 0; i < seq16.sections.size(); ++i) {
        uniqStruct.insert(seq16.sections[i].structureHash);
        if (i > 0 && seq16.sections[i].structureHash == seq16.sections[i - 1].structureHash) {
            return fail("D", "16-bar sequence has adjacent duplicate sections");
        }
    }
    if (uniqStruct.size() < 3) {
        return fail("D", "16-bar sequence has fewer than 3 distinct section structures");
    }

    // D2: Velocity-only change MUST yield structureHash diff == 0 and sectionStructureDistance == 0!
    {
        auto velModified = seq16.events;
        for (auto& e : velModified) e.velocity = std::clamp(e.velocity * 0.65, 0.1, 1.0);
        const std::string hMod = rhythm::computeSequenceStructureHash(velModified, seq16.bars, seq16.endTick);
        if (hMod != seq16.structureHash) {
            return fail("D", "Velocity-only change altered structureHash!");
        }
        const double dVel = rhythm::sectionStructureDistance(seq16.events, 0, velModified, 0);
        if (dVel > 1e-12) {
            return fail("D", "Velocity-only change produced non-zero sectionStructureDistance!");
        }
    }

    // D4: 60 BPM, 48 kHz, 16 bars -> 3,072,000 frames & MIDI 30,720 ticks matching export!
    {
        const core::Frame frames16 = rhythm::calculateLoopFrames(48000, 60000, 16);
        if (frames16 != 3072000) {
            return fail("D", "Expected 3,072,000 frames at 60 BPM / 48 kHz / 16 bars, got " +
                                 std::to_string(frames16));
        }

        // Quick 1s test source to render & export full 16-bar loop + stems + MIDI
        std::uint32_t rng = 7777u;
        drum::Channels src(2, drum::Signal(48000 * 2, 0.0));
        addPercHit(src, 48000, 0.15, 110.0, 55.0, 0.85, 0.08, 100.0, rng);
        addPercHit(src, 48000, 0.65, 420.0, 250.0, 0.55, 0.40, 80.0, rng);
        addPercHit(src, 48000, 1.15, 5200.0, 4200.0, 0.10, 0.70, 35.0, rng);
        addPercHit(src, 48000, 1.55, 1900.0, 1100.0, 0.35, 0.50, 120.0, rng);
        const fs::path srcPath = tmpDir / "bundle_d_src.wav";
        writeTestWav(srcPath, src, 48000);
        const io::WavSourceReader reader(srcPath, core::Role::Source);
        app::PreparationService prep;
        const auto idx = prep.scan(reader, {4, 50.0, analysis::SelectionVersion::MultiV2});
        rendering::MacroSettings macros;
        auto kit = app::buildActiveKit(reader, *idx, macros, 42, 0, nullptr, false, {}, {}, nullptr,
                                       &prep, rendering::AssemblyVersion::SingleV0, {}, {},
                                       rendering::ShapeVersion::OffV0, false, {});
        const auto loop16 = app::renderDrumulizeLoop(kit, pat, catalog.version(), 60000, 16, 42, 1, 0,
                                                     macros, nullptr, 0.0,
                                                     rendering::VariationVersion::OffV0, nullptr, {},
                                                     &seq16, /*renderStems=*/false);
        if (!loop16.ok || loop16.outputFrames != 3072000 ||
            static_cast<core::Frame>(loop16.loopPcm[0].size()) != 3072000) {
            return fail("D", "16-bar loop render did not produce exact 3,072,000 frames");
        }
        if (loop16.stemsRendered) {
            return fail("D", "Expected stemsRendered==false in preview mode");
        }

        app::BundleExportOptions eopts;
        eopts.exportLoop = true;
        eopts.exportStems = true;
        eopts.exportMidi = true;
        eopts.exportManifest = true;
        eopts.avoidDirCollision = false;
        const auto bRes = app::exportLoopBundle(tmpDir / "bundle_d_out", loop16, macros, eopts);
        if (!bRes.ok || bRes.midiPath.empty()) return fail("D", "exportLoopBundle failed on 16-bar loop");

        std::uint32_t eotTick = 0;
        std::size_t noteOns = 0;
        if (!inspectSmf0(bRes.midiPath, eotTick, noteOns)) {
            return fail("D", "Failed parsing exported 16-bar MIDI");
        }
        if (eotTick != 30720u) {
            return fail("D", "Expected MIDI EOT at 30,720 ticks, got " + std::to_string(eotTick));
        }
        if (noteOns != seq16.events.size()) {
            return fail("D", "MIDI Note-On count mismatch vs ResolvedSequence events");
        }
    }

    // D5: Legacy 8-bar session (missing sequenceVersion) preserves original repetition!
    {
        const fs::path legacySesPath = tmpDir / "bundle_d_legacy_session.json";
        std::ofstream out(legacySesPath, std::ios::binary | std::ios::trunc);
        out << "{\n"
            << "  \"schemaVersion\": 2,\n"
            << "  \"mode\": \"DRUMULIZE\",\n"
            << "  \"bars\": 8,\n"
            << "  \"bpmMilli\": 120000,\n"
            << "  \"rhythmId\": \"pd-standard-backbeat\",\n"
            << "  \"rhythmSeed\": \"42\",\n"
            << "  \"kitSeed\": \"42\",\n"
            << "  \"rhythmRevision\": 1,\n"
            << "  \"kitRevision\": 0,\n"
            << "  \"fidelity\": 0.7\n"
            << "}\n";
        out.close();

        const auto loaded = app::loadSessionJson(legacySesPath);
        if (loaded.sequenceVersion != rhythm::kSequenceLegacy) {
            return fail("D", "Legacy session missing sequenceVersion did not default to legacy-v0");
        }
        const auto* legacyPat = catalog.findById(loaded.rhythmId);
        if (!legacyPat) return fail("D", "Could not find pd-standard-backbeat");
        const auto legacySeq = rhythm::resolveSequence(
            catalog, *legacyPat, loaded.bars, loaded.rhythmSeed, loaded.rhythmRevision,
            rhythm::parseSequenceVersion(loaded.sequenceVersion));
        if (legacySeq.sections.size() != 2 ||
            legacySeq.sections[0].structureHash != legacySeq.sections[1].structureHash) {
            return fail("D", "Legacy 8-bar session did not preserve exact original repetition");
        }
    }

    std::cout << "[PASS] Bundle D (8/16-Bar Sections, Vel-Invariant Hash, 3,072,000f & 30,720t MIDI, Legacy 8-Bar)\n";
    return true;
}

} // namespace

int main() {
    try {
        const fs::path tmpDir = fs::temp_directory_path() / "drumulizer_sound_p5_5_smoke";
        std::error_code ec;
        fs::remove_all(tmpDir, ec);
        fs::create_directories(tmpDir);

        const fs::path bankPath = findBank();
        if (bankPath.empty()) {
            std::cerr << "[FAIL] Could not locate resources/rhythm_bank.json" << std::endl;
            return 1;
        }
        const auto catalog = rhythm::RhythmCatalog::loadFromFile(bankPath);

        bool ok = true;
        std::cout << "Running Bundle A..." << std::endl;
        ok = testBundleA(tmpDir, catalog) && ok;
        std::cout << "Running Bundle B..." << std::endl;
        ok = testBundleB(tmpDir) && ok;
        std::cout << "Running Bundle C..." << std::endl;
        ok = testBundleC(tmpDir, catalog) && ok;
        std::cout << "Running Bundle D..." << std::endl;
        ok = testBundleD(tmpDir, catalog) && ok;

        fs::remove_all(tmpDir, ec);
        if (!ok) return 1;
        std::cout << "ALL SOUND-P5.5 SMOKE BUNDLES (A, B, C, D) PASSED!" << std::endl;
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "[EXCEPTION] " << e.what() << std::endl;
        return 2;
    } catch (...) {
        std::cerr << "[EXCEPTION] unknown" << std::endl;
        return 3;
    }
}
