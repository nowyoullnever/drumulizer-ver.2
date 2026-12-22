#include "analysis.hpp"
#include "app_service.hpp"
#include "core.hpp"
#include "json.hpp"
#include "rendering.hpp"
#include "rhythm.hpp"
#include "wav.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numeric>
#include <string>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#include <shellapi.h>
#endif

namespace {

using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;

double elapsedMs(Clock::time_point a, Clock::time_point b) noexcept {
    return std::chrono::duration<double, std::milli>(b - a).count();
}

std::uint64_t peakWorkingSetBytes() noexcept {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pm{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pm, sizeof(pm))) {
        return static_cast<std::uint64_t>(pm.PeakWorkingSetSize);
    }
#endif
    return 0;
}

std::string pathToUtf8(const fs::path& p) {
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

fs::path utf8ToPath(const std::string& s) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

fs::path getExeDir() {
#ifdef _WIN32
    wchar_t buf[MAX_PATH * 4];
    const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (n > 0) return fs::path(buf).parent_path();
#endif
    return {};
}

bool hasFlag(const std::vector<std::string>& args, const std::string& flag) {
    return std::find(args.begin(), args.end(), flag) != args.end();
}

// Strict single-option getter rejecting duplicate flags (CLI-02).
std::string getOpt(const std::vector<std::string>& args, const std::string& flag,
                   const std::string& fallback = "") {
    bool found = false;
    std::string val = fallback;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == flag) {
            if (i + 1 >= args.size()) {
                throw d2::core::EngineError(d2::core::ErrorCode::InputInvalid,
                                            "Missing value for flag: " + flag);
            }
            if (found) {
                throw d2::core::EngineError(d2::core::ErrorCode::InputInvalid,
                                            "Duplicate flag: " + flag);
            }
            val = args[i + 1];
            found = true;
            ++i;
        }
    }
    return val;
}

std::vector<std::string> getOpts(const std::vector<std::string>& args, const std::string& flag) {
    std::vector<std::string> out;
    for (std::size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] == flag) {
            out.push_back(args[i + 1]);
            ++i;
        }
    }
    return out;
}

// Strict numeric parsers rejecting NaN/Inf/trailing garbage (FIX-03, CLI-02).
double parseStrictDouble(const std::string& s, const std::string& name) {
    if (s.empty()) throw d2::core::EngineError(d2::core::ErrorCode::InputInvalid, name + " is empty");
    char* end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (end != s.c_str() + s.size() || !std::isfinite(v)) {
        throw d2::core::EngineError(d2::core::ErrorCode::InputInvalid,
                                    "Invalid number for " + name + ": " + s);
    }
    return v;
}

std::uint64_t parseStrictU64(const std::string& s, const std::string& name) {
    if (s.empty() || s[0] == '-') {
        throw d2::core::EngineError(d2::core::ErrorCode::InputInvalid,
                                    "Invalid unsigned integer for " + name + ": " + s);
    }
    char* end = nullptr;
    const unsigned long long v = std::strtoull(s.c_str(), &end, 10);
    if (end != s.c_str() + s.size()) {
        throw d2::core::EngineError(d2::core::ErrorCode::InputInvalid,
                                    "Invalid unsigned integer for " + name + ": " + s);
    }
    return static_cast<std::uint64_t>(v);
}

int parseStrictInt(const std::string& s, const std::string& name) {
    if (s.empty()) throw d2::core::EngineError(d2::core::ErrorCode::InputInvalid, name + " is empty");
    char* end = nullptr;
    const long long v = std::strtoll(s.c_str(), &end, 10);
    if (end != s.c_str() + s.size()) {
        throw d2::core::EngineError(d2::core::ErrorCode::InputInvalid,
                                    "Invalid integer for " + name + ": " + s);
    }
    return static_cast<int>(v);
}

void writeTextFile(const fs::path& path, const std::string& text) {
    if (!path.parent_path().empty()) fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) throw d2::core::EngineError(d2::core::ErrorCode::ExportIo, "Cannot write output file");
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!out) throw d2::core::EngineError(d2::core::ErrorCode::ExportIo, "Failed writing output file");
}

void printUsage() {
    std::cout << "Drumulizer v2 CLI (drumulizer-lab)\n"
              << "Commands:\n"
              << "  loop           --source <wav> --out <dir> [--bpm 60..240] [--bars 1|2|4|8|16]\n"
              << "                 [--seed U64] [--rhythm ID] [--rhythm-bank <json>]\n"
              << "                 [--format float32|pcm24] [--selection legacy-v0|multi-v1|multi-v2]\n"
              << "                 [--variety 0..1] [--variation off-v0|takes-v1|takes-v2]\n"
              << "                 [--sequence legacy-v0|phrase-v1]\n"
              << "                 [--imprint 0..1] [--imprint-version off-v0|imprint-v1|imprint-v2]\n"
              << "                 [--with-kit] [--with-stems] [--with-midi]\n"
              << "  render-session --session <session.json> --out <dir> [--rhythm-bank <json>]\n"
              << "  flux-compare   --source <wav> --out <flux.json>\n"
              << "  inspect        --source <wav> --out <index.json> [--first N] [--end M]\n"
              << "                 [--sensitivity S] [--regions R] [--selection legacy-v0|multi-v1|multi-v2] [--diagnostics]\n"
              << "  compare        --source <wav> --candidate-id <ID> --out <dir> [--first N] [--end M]\n"
              << "                 [--sensitivity S] [--selection legacy-v0|multi-v1|multi-v2] [--identity I] [--punch P] [--decay D]\n"
              << "  bench          --source <wav> --repeat <N> --out <metrics.json> [--selection legacy-v0|multi-v1|multi-v2]\n"
              << "  export-kit     --source <wav> --out <dir> [--format float32|pcm24] [--selection legacy-v0|multi-v1|multi-v2]\n"
              << "                 [--imprint 0..1] [--imprint-version off-v0|imprint-v1|imprint-v2]\n"
              << "  resynth        --source <wav> [--source <wav> ...] --target <wav> --out <dir>\n"
              << "                 [--fidelity 0..1] [--variety 0..1] [--imprint 0..1] [--seed U64] [--selection legacy-v0|multi-v1|multi-v2]\n"
              << "                 [--identity I] [--punch P] [--decay D] [--character C] [--dirt R] [--mat-x X] [--mat-y Y]\n";
}

d2::analysis::SelectionVersion parseSelectionOpt(const std::vector<std::string>& args) {
    const auto s = getOpt(args, "--selection");
    if (s.empty()) return d2::analysis::SelectionVersion::MultiV2;
    return d2::analysis::parseSelectionVersion(s);
}

d2::rendering::AssemblyVersion parseAssemblyOpt(const std::vector<std::string>& args) {
    const auto s = getOpt(args, "--assembly");
    if (s.empty()) return d2::rendering::AssemblyVersion::LayersV1;
    return d2::rendering::parseAssemblyVersion(s);
}

d2::rendering::ShapeVersion parseShapeOpt(const std::vector<std::string>& args) {
    const auto s = getOpt(args, "--shape");
    if (s.empty()) return d2::rendering::ShapeVersion::ShapeV1;
    return d2::rendering::parseShapeVersion(s);
}

d2::rendering::VariationVersion parseVariationOpt(const std::vector<std::string>& args) {
    const auto s = getOpt(args, "--variation");
    if (s.empty()) return d2::rendering::VariationVersion::TakesV2;
    return d2::rendering::parseVariationVersion(s);
}

d2::rhythm::SequenceVersion parseSequenceOpt(const std::vector<std::string>& args) {
    const auto s = getOpt(args, "--sequence");
    if (s.empty()) return d2::rhythm::SequenceVersion::PhraseV1;
    return d2::rhythm::parseSequenceVersion(s);
}

double parseVarietyOpt(const std::vector<std::string>& args, double defaultVal = 0.5) {
    const auto s = getOpt(args, "--variety");
    if (s.empty()) return defaultVal;
    return d2::rendering::validateVariety(parseStrictDouble(s, "--variety"));
}

d2::rendering::ImprintSettings parseImprintOpt(const std::vector<std::string>& args,
                                               double defaultAmount = 0.35) {
    d2::rendering::ImprintSettings imp;
    const auto vs = getOpt(args, "--imprint-version");
    imp.version = vs.empty() ? d2::rendering::ImprintVersion::ImprintV2
                             : d2::rendering::parseImprintVersion(vs);
    const auto as = getOpt(args, "--imprint");
    imp.amount = as.empty()
                     ? ((imp.version != d2::rendering::ImprintVersion::OffV0) ? defaultAmount : 0.0)
                     : d2::rendering::validateImprint(parseStrictDouble(as, "--imprint"));
    if (imp.version == d2::rendering::ImprintVersion::OffV0) imp.amount = 0.0;
    return imp;
}

d2::rendering::MacroSettings parseMacrosFromArgs(const std::vector<std::string>& args) {
    d2::rendering::MacroSettings m;
    if (auto s = getOpt(args, "--identity"); !s.empty()) m.identity = parseStrictDouble(s, "--identity");
    if (auto s = getOpt(args, "--punch"); !s.empty()) m.punch = parseStrictDouble(s, "--punch");
    if (auto s = getOpt(args, "--decay"); !s.empty()) m.decay = parseStrictDouble(s, "--decay");
    if (auto s = getOpt(args, "--character"); !s.empty()) m.character = parseStrictDouble(s, "--character");
    if (auto s = getOpt(args, "--dirt"); !s.empty()) m.dirt = parseStrictDouble(s, "--dirt");
    if (auto s = getOpt(args, "--mat-x"); !s.empty()) m.materialX = parseStrictDouble(s, "--mat-x");
    if (auto s = getOpt(args, "--mat-y"); !s.empty()) m.materialY = parseStrictDouble(s, "--mat-y");
    return m;
}

int cmdLoop(const std::vector<std::string>& args) {
    const std::string srcStr = getOpt(args, "--source");
    const std::string outStr = getOpt(args, "--out");
    if (srcStr.empty() || outStr.empty()) {
        std::cerr << "Usage: drumulizer-lab loop --source <wav> --out <dir> [--bpm 120] [--bars 2] [--seed 42]\n";
        return 2;
    }

    const double bpm = parseStrictDouble(getOpt(args, "--bpm", "120"), "--bpm");
    const int bpmMilli = static_cast<int>(std::llround(bpm * 1000.0));
    const int bars = parseStrictInt(getOpt(args, "--bars", "2"), "--bars");
    const std::uint64_t seed = parseStrictU64(getOpt(args, "--seed", "42"), "--seed");
    const std::string rhythmId = getOpt(args, "--rhythm");
    const std::string fmtStr = getOpt(args, "--format", "float32");
    if (fmtStr != "float32" && fmtStr != "pcm24") {
        throw d2::core::EngineError(d2::core::ErrorCode::InputInvalid, "Invalid --format (use float32|pcm24)");
    }
    const auto fmt = (fmtStr == "pcm24") ? d2::io::WavFormat::Pcm24 : d2::io::WavFormat::Float32;
    const auto macros = parseMacrosFromArgs(args);

    std::string bankStr = getOpt(args, "--rhythm-bank");
    fs::path bankPath = bankStr.empty() ? d2::rhythm::RhythmCatalog::findDefaultBankPath(getExeDir())
                                        : utf8ToPath(bankStr);
    const auto catalog = d2::rhythm::RhythmCatalog::loadFromFile(bankPath);

    const auto selVer = parseSelectionOpt(args);
    const auto asmVer = parseAssemblyOpt(args);
    const auto shpVer = parseShapeOpt(args);
    const auto varVer = parseVariationOpt(args);
    const auto seqVer = parseSequenceOpt(args);
    const double variety = (varVer == d2::rendering::VariationVersion::OffV0)
                               ? 0.0
                               : parseVarietyOpt(args, 0.5);
    const auto imprint = parseImprintOpt(args, 0.35);
    d2::analysis::IndexOptions iopts;
    iopts.selection = selVer;

    const auto t0 = Clock::now();
    const d2::io::WavSourceReader reader(utf8ToPath(srcStr), d2::core::Role::Source);
    const auto t1 = Clock::now();
    d2::app::PreparationService prep;
    const auto idxPtr = prep.scan(reader, iopts);
    const auto& idx = *idxPtr;
    if (idx.silent) {
        throw d2::core::EngineError(d2::core::ErrorCode::Silent, "SOURCE is silent; loop not generated");
    }
    if (idx.candidates.empty()) {
        throw d2::core::EngineError(d2::core::ErrorCode::NoCandidate, "No candidates detected in SOURCE");
    }

    const d2::rhythm::RhythmPattern* patPtr = nullptr;
    if (!rhythmId.empty()) {
        patPtr = catalog.findById(rhythmId);
        if (!patPtr) {
            throw d2::core::EngineError(d2::core::ErrorCode::NotFound, "Rhythm ID not found: " + rhythmId);
        }
    } else {
        patPtr = &catalog.selectDeterministic(seed, 1, bars);
    }
    const auto resolvedSeq = d2::rhythm::resolveSequence(catalog, *patPtr, bars, seed, 1, seqVer);

    const auto t2 = Clock::now();
    auto kit = d2::app::buildActiveKit(reader, idx, macros, seed, 0, nullptr, false, {}, {},
                                       nullptr, &prep, asmVer, {}, {}, shpVer, false, imprint);
    d2::app::prepareLoopTakes(reader, idx, kit, *patPtr, bpmMilli, bars, macros, seed, variety,
                              varVer, asmVer, shpVer, &prep, nullptr, nullptr, false, {}, imprint,
                              &resolvedSeq);
    const auto t3 = Clock::now();
    const bool wantStems = hasFlag(args, "--with-stems");
    auto loop = d2::app::renderDrumulizeLoop(kit, *patPtr, catalog.version(), bpmMilli, bars, seed,
                                             1, 0, macros, nullptr, variety, varVer, nullptr, {},
                                             &resolvedSeq, wantStems);
    loop.timings.loadMs = elapsedMs(t0, t1);
    loop.timings.scanMs = idx.scanMs;
    loop.timings.shortlistMs = idx.shortlistMs;
    loop.timings.kitPrepMs = elapsedMs(t2, t3);
    loop.timings.totalMs = elapsedMs(t0, Clock::now());

    if (!loop.ok) {
        throw d2::core::EngineError(loop.status, loop.reason);
    }

    d2::app::BundleExportOptions eopts;
    eopts.exportLoop = true;
    eopts.exportKit = hasFlag(args, "--with-kit");
    eopts.exportStems = hasFlag(args, "--with-stems");
    eopts.exportMidi = hasFlag(args, "--with-midi");
    eopts.exportManifest = true;
    eopts.format = fmt;
    eopts.avoidDirCollision = false;

    const auto bRes = d2::app::exportLoopBundle(utf8ToPath(outStr), loop, macros, eopts);
    if (!bRes.ok) {
        throw d2::core::EngineError(d2::core::ErrorCode::ExportIo, bRes.errorMessage);
    }

    d2::app::SessionFileState ses;
    ses.mode = d2::core::Mode::Drumulize;
    ses.sourcePath = srcStr;
    ses.sourceFingerprint = reader.info().contentFingerprint;
    ses.sourceFirstFrame = reader.info().firstSourceFrame;
    ses.sourceEndFrame = reader.info().endSourceFrame;
    ses.sampleRate = loop.sampleRate;
    ses.bpmMilli = bpmMilli;
    ses.bars = bars;
    ses.rhythmSeed = seed;
    ses.kitSeed = seed;
    ses.rhythmRevision = 1;
    ses.kitRevision = 0;
    ses.catalogVersion = catalog.version();
    ses.rhythmId = patPtr->id;
    ses.rhythmHash = patPtr->timingHash;
    for (int i = 0; i < d2::app::kKitSlotCount; ++i) {
        const auto& sl = loop.kit.slots[static_cast<std::size_t>(i)];
        ses.kitCandidateIds[static_cast<std::size_t>(i)] = sl.candidateId;
        ses.bodyLocks[static_cast<std::size_t>(i)] = sl.bodyLocked;
        ses.attackLocks[static_cast<std::size_t>(i)] = sl.attackLocked;
        ses.surfaceRevisions[static_cast<std::size_t>(i)] = sl.surfaceRevision;
        ses.slotRevisions[static_cast<std::size_t>(i)] = sl.slotRevision;
        if (!sl.plan.bodyId.empty()) ses.slotPlans[static_cast<std::size_t>(i)] = sl.plan;
        ses.slotTakes[static_cast<std::size_t>(i)] = sl.takes;
    }
    ses.macros = macros;
    ses.exportFormat = fmtStr;
    ses.sourceSelectionVersion = std::string(d2::analysis::selectionVersionString(selVer));
    ses.assemblyVersion = std::string(d2::rendering::assemblyVersionString(asmVer));
    ses.shapeVersion = std::string(d2::rendering::shapeVersionString(shpVer));
    ses.variationVersion = std::string(d2::rendering::variationVersionString(varVer));
    ses.variety = variety;
    ses.imprintVersion = std::string(d2::rendering::imprintVersionString(imprint.version));
    ses.imprint = imprint.amount;
    ses.sequenceVersion = std::string(d2::rhythm::sequenceVersionString(seqVer));
    ses.resolvedSequence = loop.sequence;
    ses.hitChoices = loop.hitChoices;
    d2::app::saveSessionJson(bRes.outputDir / "session.json", ses);
    return 0;
}

int cmdRenderSession(const std::vector<std::string>& args) {
    const std::string sesStr = getOpt(args, "--session");
    const std::string outStr = getOpt(args, "--out");
    if (sesStr.empty() || outStr.empty()) {
        std::cerr << "Usage: drumulizer-lab render-session --session <session.json> --out <dir>\n";
        return 2;
    }
    const auto ses = d2::app::loadSessionJson(utf8ToPath(sesStr));
    if (ses.sourcePath.empty()) {
        throw d2::core::EngineError(d2::core::ErrorCode::InputInvalid, "Session missing sourcePath");
    }
    d2::io::ReadOptions ro;
    ro.firstFrame = ses.sourceFirstFrame;
    ro.endFrame = ses.sourceEndFrame;
    const d2::io::WavSourceReader reader(utf8ToPath(ses.sourcePath), d2::core::Role::Source, ro);
    if (!ses.sourceFingerprint.empty() && reader.info().contentFingerprint != ses.sourceFingerprint) {
        throw d2::core::EngineError(d2::core::ErrorCode::SourceChanged,
                                    "SOURCE content fingerprint does not match session");
    }
    d2::analysis::IndexOptions sesOpts;
    sesOpts.regions = 12;
    sesOpts.sensitivity = ses.sensitivity;
    sesOpts.selection = d2::analysis::parseSelectionVersion(ses.sourceSelectionVersion);
    const auto asmVer = d2::rendering::parseAssemblyVersion(ses.assemblyVersion);
    const auto shpVer = d2::rendering::parseShapeVersion(ses.shapeVersion);
    const auto varVer = d2::rendering::parseVariationVersion(ses.variationVersion);
    d2::rendering::ImprintSettings sesImprint;
    sesImprint.version = d2::rendering::parseImprintVersion(ses.imprintVersion);
    sesImprint.amount = ses.imprint;
    for (const auto& cid : ses.kitCandidateIds) {
        if (!cid.empty()) sesOpts.protectedCandidateIds.push_back(cid);
    }
    for (const auto& optPlan : ses.slotPlans) {
        if (!optPlan.has_value()) continue;
        if (!optPlan->bodyId.empty()) sesOpts.protectedCandidateIds.push_back(optPlan->bodyId);
        for (const auto& optL : optPlan->layers) {
            if (optL.has_value() && !optL->candidateId.empty()) {
                sesOpts.protectedCandidateIds.push_back(optL->candidateId);
            }
        }
    }
    for (const auto& takes : ses.slotTakes) {
        for (const auto& t : takes) {
            if (!t.plan.bodyId.empty()) sesOpts.protectedCandidateIds.push_back(t.plan.bodyId);
            for (const auto& optL : t.plan.layers) {
                if (optL.has_value() && !optL->candidateId.empty()) {
                    sesOpts.protectedCandidateIds.push_back(optL->candidateId);
                }
            }
        }
    }
    d2::app::PreparationService prep;
    const auto idxPtr = prep.scan(reader, sesOpts);
    const auto& idx = *idxPtr;

    std::string bankStr = getOpt(args, "--rhythm-bank");
    fs::path bankPath = bankStr.empty() ? d2::rhythm::RhythmCatalog::findDefaultBankPath(getExeDir())
                                        : utf8ToPath(bankStr);
    const auto catalog = d2::rhythm::RhythmCatalog::loadFromFile(bankPath);
    const auto* pat = catalog.findById(ses.rhythmId);
    if (!pat) {
        throw d2::core::EngineError(d2::core::ErrorCode::NotFound,
                                    "Rhythm pattern in session not found: " + ses.rhythmId);
    }

    const auto seqVer = d2::rhythm::parseSequenceVersion(ses.sequenceVersion);
    const auto resolvedSeq =
        ses.resolvedSequence.has_value()
            ? *ses.resolvedSequence
            : d2::rhythm::resolveSequence(catalog, *pat, ses.bars, ses.rhythmSeed,
                                          ses.rhythmRevision, seqVer);

    std::vector<std::string> forced(ses.kitCandidateIds.begin(), ses.kitCandidateIds.end());
    auto kit = d2::app::buildActiveKit(reader, idx, ses.macros, ses.kitSeed, ses.kitRevision,
                                       nullptr, ses.kitLocked, ses.slotLocks, forced, nullptr,
                                       &prep, asmVer, ses.bodyLocks, ses.slotPlans, shpVer, false,
                                       sesImprint, ses.attackLocks);
    bool hasSavedTakes = false;
    for (int i = 0; i < d2::app::kKitSlotCount; ++i) {
        auto& sl = kit.slots[static_cast<std::size_t>(i)];
        sl.slotRevision = ses.slotRevisions[static_cast<std::size_t>(i)];
        if (!ses.slotTakes[static_cast<std::size_t>(i)].empty()) {
            sl.takes = ses.slotTakes[static_cast<std::size_t>(i)];
            hasSavedTakes = true;
        }
    }
    const auto* savedChoices = ses.hitChoices.empty() ? nullptr : &ses.hitChoices;
    d2::app::prepareLoopTakes(reader, idx, kit, *pat, ses.bpmMilli, ses.bars, ses.macros,
                              ses.kitSeed, ses.variety, varVer, asmVer, shpVer, &prep, nullptr,
                              savedChoices, hasSavedTakes, {}, sesImprint, &resolvedSeq);
    const auto loop = d2::app::renderDrumulizeLoop(kit, *pat, catalog.version(), ses.bpmMilli,
                                                   ses.bars, ses.rhythmSeed, ses.rhythmRevision,
                                                   ses.kitRevision, ses.macros, nullptr,
                                                   ses.variety, varVer, savedChoices, {},
                                                   &resolvedSeq, false);
    if (!loop.ok) throw d2::core::EngineError(loop.status, loop.reason);

    d2::app::BundleExportOptions eopts;
    eopts.exportLoop = true;
    eopts.exportManifest = true;
    eopts.format = (ses.exportFormat == "pcm24") ? d2::io::WavFormat::Pcm24 : d2::io::WavFormat::Float32;
    eopts.avoidDirCollision = false;
    const auto bRes = d2::app::exportLoopBundle(utf8ToPath(outStr), loop, ses.macros, eopts);
    return bRes.ok ? 0 : 1;
}

int cmdFluxCompare(const std::vector<std::string>& args) {
    const std::string srcStr = getOpt(args, "--source");
    const std::string outStr = getOpt(args, "--out");
    if (srcStr.empty() || outStr.empty()) {
        std::cerr << "Usage: drumulizer-lab flux-compare --source <wav> --out <flux.json>\n";
        return 2;
    }
    const d2::io::WavSourceReader reader(utf8ToPath(srcStr), d2::core::Role::Source);
    const auto rows = d2::analysis::analyzeMultiBandFlux(reader);
    std::ostringstream js;
    js << "{\n  \"schemaVersion\": 2,\n"
       << "  \"inputFingerprint\": " << d2::core::json::quote(reader.info().contentFingerprint) << ",\n"
       << "  \"binCount\": " << rows.size() << ",\n  \"rows\": [\n";
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto& r = rows[i];
        js << "    {\"bin\": " << r.binIndex << ", \"startFrame\": " << r.startFrame
           << ", \"rms\": " << d2::core::json::number(r.rms)
           << ", \"rmsNovelty\": " << d2::core::json::number(r.rmsNovelty)
           << ", \"multiBandFlux\": " << d2::core::json::number(r.multiBandFlux) << "}"
           << (i + 1 < rows.size() ? "," : "") << "\n";
    }
    js << "  ]\n}\n";
    writeTextFile(utf8ToPath(outStr), js.str());
    return 0;
}

int cmdInspect(const std::vector<std::string>& args) {
    const std::string srcStr = getOpt(args, "--source");
    const std::string outStr = getOpt(args, "--out");
    if (srcStr.empty() || outStr.empty()) {
        std::cerr << "Usage: drumulizer-lab inspect --source <wav> --out <index.json> "
                     "[--first N] [--end M] [--sensitivity S]\n";
        return 2;
    }

    d2::io::ReadOptions ro;
    const std::string firstStr = getOpt(args, "--first");
    const std::string endStr = getOpt(args, "--end");
    if (!firstStr.empty()) ro.firstFrame = std::stoll(firstStr);
    if (!endStr.empty()) ro.endFrame = std::stoll(endStr);

    d2::analysis::IndexOptions io;
    const std::string sensStr = getOpt(args, "--sensitivity");
    if (!sensStr.empty()) io.sensitivity = parseStrictDouble(sensStr, "--sensitivity");
    const std::string regStr = getOpt(args, "--regions");
    if (!regStr.empty()) io.regions = parseStrictInt(regStr, "--regions");
    io.selection = parseSelectionOpt(args);
    io.collectDiagnostics = hasFlag(args, "--diagnostics");

    const d2::io::WavSourceReader reader(utf8ToPath(srcStr), d2::core::Role::Source, ro);
    const auto idx = d2::analysis::scanSource(reader, io);
    const auto& inf = reader.info();

    auto safeNum = [](double v) -> std::string {
        return std::isfinite(v) ? d2::core::json::number(v) : "null";
    };

    std::ostringstream js;
    js << "{\n";
    js << "  \"schemaVersion\": " << d2::core::kSchemaVersion << ",\n";
    js << "  \"engineRevision\": " << d2::core::json::quote(d2::core::kEngineRevision) << ",\n";
    js << "  \"analysisVersion\": " << d2::core::json::quote(d2::core::kAnalysisVersion) << ",\n";
    js << "  \"sourceSelectionVersion\": "
       << d2::core::json::quote(d2::analysis::selectionVersionString(idx.selectionVersion)) << ",\n";
    js << "  \"featureVersion\": " << d2::core::json::quote(idx.featureVersion) << ",\n";
    js << "  \"inputFingerprint\": " << d2::core::json::quote(inf.contentFingerprint) << ",\n";
    js << "  \"role\": \"SOURCE\",\n";
    js << "  \"firstFrame\": " << inf.firstSourceFrame << ",\n";
    js << "  \"endFrame\": " << inf.endSourceFrame << ",\n";
    js << "  \"sourceHz\": " << inf.sourceHz << ",\n";
    js << "  \"engineHz\": " << inf.engineHz << ",\n";
    js << "  \"channels\": " << inf.channels << ",\n";
    js << "  \"engineFrames\": " << inf.engineFrames << ",\n";
    js << "  \"silent\": " << (idx.silent ? "true" : "false") << ",\n";
    js << "  \"probeCount\": " << idx.probes.size() << ",\n";
    js << "  \"effectiveRegions\": " << idx.effectiveRegions << ",\n";
    js << "  \"coarseBudget\": " << idx.coarseBudget << ",\n";
    js << "  \"detailBudget\": " << idx.detailBudget << ",\n";
    js << "  \"coarseCount\": " << idx.coarseCount << ",\n";
    js << "  \"detailedCount\": " << idx.detailedCount << ",\n";
    js << "  \"finalCount\": " << idx.candidates.size() << ",\n";
    js << "  \"nearDuplicateCount\": " << idx.nearDuplicateCount << ",\n";
    js << "  \"pathPassCounts\": {\"attack\": " << idx.pathPassCounts[0]
       << ", \"sustain\": " << idx.pathPassCounts[1]
       << ", \"friction\": " << idx.pathPassCounts[2]
       << ", \"tail\": " << idx.pathPassCounts[3]
       << ", \"transition\": " << idx.pathPassCounts[4] << "},\n";
    js << "  \"scanMs\": " << safeNum(idx.scanMs) << ",\n";
    js << "  \"selectMs\": " << safeNum(idx.selectMs) << ",\n";
    js << "  \"measureMs\": " << safeNum(idx.measureMs) << ",\n";
    js << "  \"shortlistMs\": " << safeNum(idx.shortlistMs) << ",\n";
    js << "  \"extraMemoryBytes\": " << idx.extraMemoryBytes << ",\n";
    if (io.collectDiagnostics) {
        js << "  \"diagnostics\": {\"rejectedBelowFloor\": " << idx.diagnostics.rejectedBelowFloor
           << ", \"rejectedTimeOverlap\": " << idx.diagnostics.rejectedTimeOverlap
           << ", \"rejectedNearTimbre\": " << idx.diagnostics.rejectedNearTimbre
           << ", \"rejectedBudget\": " << idx.diagnostics.rejectedBudget
           << ", \"rejectedInsufficientObs\": " << idx.diagnostics.rejectedInsufficientObs << "},\n";
    }
    js << "  \"parameters\": {\"sensitivity\": " << safeNum(io.sensitivity)
       << ", \"regions\": " << io.regions << "},\n";
    js << "  \"status\": " << d2::core::json::quote(idx.silent ? "SILENT" : "OK") << ",\n";
    js << "  \"candidates\": [\n";
    for (std::size_t i = 0; i < idx.candidates.size(); ++i) {
        const auto& c = idx.candidates[i];
        const auto& sf = c.sourceFeatures;
        js << "    {\n";
        js << "      \"id\": " << d2::core::json::quote(c.id) << ",\n";
        js << "      \"kind\": " << d2::core::json::quote(c.attack ? "attack" : "sustained") << ",\n";
        js << "      \"binIndex\": " << c.binIndex << ",\n";
        js << "      \"binStartFrame\": " << c.binStartFrame << ",\n";
        js << "      \"impactFrame\": " << c.impactFrame << ",\n";
        js << "      \"sourceFrame\": " << c.sourceFrame << ",\n";
        js << "      \"score\": " << safeNum(c.score) << ",\n";
        js << "      \"selectionUtility\": " << safeNum(c.selectionUtility) << ",\n";
        js << "      \"centroidHz\": " << safeNum(sf.hasDetailedFeatures ? sf.centroidHz : c.timbre.spectralCentroidHz) << ",\n";
        js << "      \"flatness\": " << safeNum(sf.hasDetailedFeatures ? sf.flatness : c.timbre.spectralFlatness) << ",\n";
        js << "      \"evidence\": [";
        for (std::size_t k = 0; k < 5; ++k) js << (k ? ", " : "") << safeNum(sf.evidence[k]);
        js << "],\n";
        js << "      \"affinity\": [";
        for (std::size_t k = 0; k < 4; ++k) js << (k ? ", " : "") << safeNum(sf.affinity[k]);
        js << "],\n";
        js << "      \"bandShare\": [";
        for (std::size_t k = 0; k < 6; ++k) js << (k ? ", " : "") << safeNum(sf.bandShare[k]);
        js << "],\n";
        js << "      \"low40to90\": " << safeNum(sf.low40to90) << ",\n";
        js << "      \"low90to180\": " << safeNum(sf.low90to180) << ",\n";
        js << "      \"decayMs\": [";
        for (std::size_t k = 0; k < 4; ++k) js << (k ? ", " : "") << (sf.decayValid[k] ? safeNum(sf.decayMs[k]) : "null");
        js << "],\n";
        js << "      \"decayValid\": [";
        for (std::size_t k = 0; k < 4; ++k) js << (k ? ", " : "") << (sf.decayValid[k] ? "true" : "false");
        js << "],\n";
        js << "      \"decayMeasured\": [";
        for (std::size_t k = 0; k < 4; ++k) js << (k ? ", " : "") << (sf.decayMeasured[k] ? "true" : "false");
        js << "],\n";
        js << "      \"earlyRatio\": " << safeNum(sf.earlyRatio) << ",\n";
        js << "      \"periodicity\": " << (sf.periodicityValid ? safeNum(sf.periodicity) : "null") << ",\n";
        js << "      \"stereoCorr\": " << (sf.stereoValid ? safeNum(sf.stereoCorr) : "null") << ",\n";
        js << "      \"observedMs\": " << safeNum(sf.observedMs) << ",\n";
        js << "      \"usedWindowMask\": " << static_cast<int>(sf.usedWindowMask) << ",\n";
        js << "      \"truncationReason\": " << d2::core::json::quote(sf.truncationReason) << ",\n";
        js << "      \"nearestId\": " << (sf.nearestId.empty() ? "null" : d2::core::json::quote(sf.nearestId)) << ",\n";
        js << "      \"nearestDistance\": " << (sf.nearestDistance >= 0.0f ? safeNum(sf.nearestDistance) : "null") << ",\n";
        js << "      \"nearDuplicate\": " << (sf.nearDuplicate ? "true" : "false") << "\n";
        js << "    }" << (i + 1 < idx.candidates.size() ? "," : "") << "\n";
    }
    js << "  ]\n}\n";
    writeTextFile(utf8ToPath(outStr), js.str());
    return 0;
}

int cmdCompare(const std::vector<std::string>& args) {
    const std::string srcStr = getOpt(args, "--source");
    const std::string candId = getOpt(args, "--candidate-id");
    const std::string outStr = getOpt(args, "--out");
    if (srcStr.empty() || candId.empty() || outStr.empty()) {
        std::cerr << "Usage: drumulizer-lab compare --source <wav> --candidate-id <ID> "
                     "--out <dir> [--identity I] [--punch P] [--decay D]\n";
        return 2;
    }

    drum::Settings p;
    if (auto s = getOpt(args, "--identity"); !s.empty()) p.identity = parseStrictDouble(s, "--identity");
    if (auto s = getOpt(args, "--punch"); !s.empty()) p.punch = parseStrictDouble(s, "--punch");
    if (auto s = getOpt(args, "--decay"); !s.empty()) p.decay = parseStrictDouble(s, "--decay");

    d2::io::ReadOptions ro;
    if (auto s = getOpt(args, "--first"); !s.empty()) ro.firstFrame = std::stoll(s);
    if (auto s = getOpt(args, "--end"); !s.empty()) ro.endFrame = std::stoll(s);
    d2::analysis::IndexOptions iopts;
    if (auto s = getOpt(args, "--sensitivity"); !s.empty()) iopts.sensitivity = parseStrictDouble(s, "--sensitivity");
    iopts.selection = parseSelectionOpt(args);

    const d2::io::WavSourceReader reader(utf8ToPath(srcStr), d2::core::Role::Source, ro);
    const auto idx = d2::analysis::scanSource(reader, iopts);
    const auto it = std::find_if(idx.candidates.begin(), idx.candidates.end(),
                                 [&](const auto& c) { return c.id == candId; });
    if (it == idx.candidates.end()) {
        throw d2::core::EngineError(d2::core::ErrorCode::NotFound,
                                    "Candidate ID not found in source index");
    }

    const auto& inf = reader.info();
    const auto win =
        d2::analysis::gatherWindow(reader, idx.probes[static_cast<std::size_t>(it->binIndex)],
                                   it->attack);
    const auto parts = d2::core::ref::split(win.pcm, inf.engineHz);
    const auto prod = d2::rendering::renderABCDVariants(win, parts, inf.engineHz, p);
    const auto aud = d2::rendering::matchAuditionLoudness(prod, inf.engineHz);

    const fs::path outDir = utf8ToPath(outStr);
    fs::create_directories(outDir);

    static constexpr std::array<const char*, 4> names = {"A", "B", "C", "D"};
    const auto& toSave = aud.valid ? aud.matched : prod.buffers;
    for (std::size_t k = 0; k < 4; ++k) {
        d2::io::writeWavAtomic(outDir / (std::string("variant_") + names[k] + ".wav"), toSave[k],
                               inf.engineHz, d2::io::WavFormat::Float32, false);
    }

    std::array<int, 4> order = {0, 1, 2, 3};
    const std::string seedStr = inf.contentFingerprint + it->id;
    std::uint32_t h = 2166136261u;
    for (unsigned char ch : seedStr) {
        h ^= ch;
        h *= 16777619u;
    }
    for (int i = 3; i > 0; --i) {
        h = h * 1664525u + 1013904223u;
        const int j = static_cast<int>(h % static_cast<std::uint32_t>(i + 1));
        std::swap(order[static_cast<std::size_t>(i)], order[static_cast<std::size_t>(j)]);
    }

    std::ostringstream blind;
    blind << "blind_id,variant,matched_gain,raw_rms_100ms,raw_peak\n";
    for (std::size_t b = 0; b < 4; ++b) {
        const std::size_t k = static_cast<std::size_t>(order[b]);
        blind << "BLIND_" << (b + 1) << "," << names[k] << ","
              << (aud.valid ? d2::core::json::number(aud.matchedGains[k]) : "null") << ","
              << d2::core::json::number(prod.rawRms[k]) << ","
              << d2::core::json::number(prod.rawPeaks[k]) << "\n";
    }
    writeTextFile(outDir / "blind_key.csv", blind.str());

    std::ostringstream js;
    js << "{\n";
    js << "  \"schemaVersion\": " << d2::core::kSchemaVersion << ",\n";
    js << "  \"engineRevision\": " << d2::core::json::quote(d2::core::kEngineRevision) << ",\n";
    js << "  \"inputFingerprint\": " << d2::core::json::quote(inf.contentFingerprint) << ",\n";
    js << "  \"role\": \"SOURCE\",\n";
    js << "  \"firstFrame\": " << inf.firstSourceFrame << ",\n";
    js << "  \"endFrame\": " << inf.endSourceFrame << ",\n";
    js << "  \"sourceHz\": " << inf.sourceHz << ",\n";
    js << "  \"engineHz\": " << inf.engineHz << ",\n";
    js << "  \"channels\": " << inf.channels << ",\n";
    js << "  \"candidateId\": " << d2::core::json::quote(it->id) << ",\n";
    js << "  \"impactFrame\": " << (win.base + win.hit) << ",\n";
    js << "  \"leadFrames\": " << prod.leadFrames << ",\n";
    js << "  \"zeroPadHeadFrames\": " << win.zeroPadHeadFrames << ",\n";
    js << "  \"zeroPadTailFrames\": " << win.zeroPadTailFrames << ",\n";
    js << "  \"auditionMatched\": " << (aud.valid ? "true" : "false") << ",\n";
    js << "  \"parameters\": {\"identity\": " << d2::core::json::number(p.identity)
       << ", \"punch\": " << d2::core::json::number(p.punch)
       << ", \"decay\": " << d2::core::json::number(p.decay) << "},\n";
    js << "  \"status\": \"OK\",\n";
    js << "  \"variants\": {\n";
    for (std::size_t k = 0; k < 4; ++k) {
        js << "    " << d2::core::json::quote(names[k]) << ": {"
           << "\"rawPeak\": " << d2::core::json::number(prod.rawPeaks[k])
           << ", \"rawRms100ms\": " << d2::core::json::number(prod.rawRms[k])
           << ", \"matchedGain\": "
           << (aud.valid ? d2::core::json::number(aud.matchedGains[k]) : "null") << "}"
           << (k < 3 ? "," : "") << "\n";
    }
    js << "  }\n}\n";
    writeTextFile(outDir / "metrics.json", js.str());
    return 0;
}

int cmdBench(const std::vector<std::string>& args) {
    const std::string srcStr = getOpt(args, "--source");
    const std::string outStr = getOpt(args, "--out");
    const int repeat = std::max(1, parseStrictInt(getOpt(args, "--repeat", "3"), "--repeat"));
    if (srcStr.empty() || outStr.empty()) {
        std::cerr << "Usage: drumulizer-lab bench --source <wav> --repeat <N> --out <metrics.json>\n";
        return 2;
    }

    const fs::path srcPath = utf8ToPath(srcStr);
    std::vector<double> loadMs, scanMs, shortlistMs, stnMs, previewMs, totalMs;
    std::size_t lastCands = 0;
    std::size_t lastProbes = 0;
    d2::io::SourceInfo lastInfo;

    const auto selVer = parseSelectionOpt(args);
    d2::analysis::IndexOptions iopts;
    iopts.selection = selVer;

    for (int r = 0; r < repeat; ++r) {
        const auto t0 = Clock::now();
        d2::io::WavSourceReader reader(srcPath, d2::core::Role::Source);
        const auto t1 = Clock::now();
        const auto idx = d2::analysis::scanSource(reader, iopts);
        double stnAcc = 0.0;
        double prvAcc = 0.0;
        for (const auto& c : idx.candidates) {
            const auto win = d2::analysis::gatherWindow(
                reader, idx.probes[static_cast<std::size_t>(c.binIndex)], c.attack);
            const auto ts0 = Clock::now();
            const auto parts = d2::core::ref::split(win.pcm, reader.info().engineHz);
            const auto ts1 = Clock::now();
            const auto out = d2::core::ref::preview(parts, reader.info().engineHz, win.hit,
                                                    reader.info().engineHz / 5, {});
            const auto ts2 = Clock::now();
            (void)out;
            stnAcc += elapsedMs(ts0, ts1);
            prvAcc += elapsedMs(ts1, ts2);
        }
        const auto t3 = Clock::now();

        loadMs.push_back(elapsedMs(t0, t1));
        scanMs.push_back(idx.scanMs);
        shortlistMs.push_back(idx.shortlistMs);
        stnMs.push_back(stnAcc);
        previewMs.push_back(prvAcc);
        totalMs.push_back(elapsedMs(t0, t3));
        lastCands = idx.candidates.size();
        lastProbes = idx.probes.size();
        lastInfo = reader.info();
    }

    auto median = [](std::vector<double> v) {
        std::sort(v.begin(), v.end());
        return v[v.size() / 2];
    };

    std::ostringstream js;
    js << "{\n";
    js << "  \"schemaVersion\": " << d2::core::kSchemaVersion << ",\n";
    js << "  \"engineRevision\": " << d2::core::json::quote(d2::core::kEngineRevision) << ",\n";
    js << "  \"inputFingerprint\": " << d2::core::json::quote(lastInfo.contentFingerprint) << ",\n";
    js << "  \"role\": \"SOURCE\",\n";
    js << "  \"firstFrame\": " << lastInfo.firstSourceFrame << ",\n";
    js << "  \"endFrame\": " << lastInfo.endSourceFrame << ",\n";
    js << "  \"sourceHz\": " << lastInfo.sourceHz << ",\n";
    js << "  \"engineHz\": " << lastInfo.engineHz << ",\n";
    js << "  \"channels\": " << lastInfo.channels << ",\n";
    js << "  \"repeat\": " << repeat << ",\n";
    js << "  \"probeCount\": " << lastProbes << ",\n";
    js << "  \"candidateCount\": " << lastCands << ",\n";
    js << "  \"medianLoadMs\": " << d2::core::json::number(median(loadMs)) << ",\n";
    js << "  \"medianScanMs\": " << d2::core::json::number(median(scanMs)) << ",\n";
    js << "  \"medianShortlistMs\": " << d2::core::json::number(median(shortlistMs)) << ",\n";
    js << "  \"medianStnMs\": " << d2::core::json::number(median(stnMs)) << ",\n";
    js << "  \"medianPreviewMs\": " << d2::core::json::number(median(previewMs)) << ",\n";
    js << "  \"medianTotalMs\": " << d2::core::json::number(median(totalMs)) << ",\n";
    js << "  \"peakWorkingSetBytes\": " << peakWorkingSetBytes() << ",\n";
    js << "  \"parameters\": {},\n";
    js << "  \"status\": \"OK\"\n}\n";
    writeTextFile(utf8ToPath(outStr), js.str());
    return 0;
}

int cmdExportKit(const std::vector<std::string>& args) {
    const std::string srcStr = getOpt(args, "--source");
    const std::string outStr = getOpt(args, "--out");
    const std::string fmtStr = getOpt(args, "--format", "float32");
    if (srcStr.empty() || outStr.empty()) {
        std::cerr << "Usage: drumulizer-lab export-kit --source <wav> --out <dir> "
                     "[--format float32|pcm24]\n";
        return 2;
    }

    const auto fmt = (fmtStr == "pcm24") ? d2::io::WavFormat::Pcm24 : d2::io::WavFormat::Float32;
    const d2::io::WavSourceReader reader(utf8ToPath(srcStr), d2::core::Role::Source);
    d2::app::PreparationService prep;
    d2::analysis::IndexOptions iopts;
    iopts.selection = parseSelectionOpt(args);
    const auto index = prep.scan(reader, iopts);
    const auto& idx = *index;
    const auto& inf = reader.info();
    const auto macros = parseMacrosFromArgs(args);
    const auto asmVer = parseAssemblyOpt(args);
    const auto shpVer = parseShapeOpt(args);
    const auto imprint = parseImprintOpt(args, 0.35);

    std::vector<d2::rendering::KitExportItem> items;
    for (const auto& c : idx.candidates) {
        auto mat = prep.material(reader, idx, c, macros, nullptr, asmVer, shpVer, imprint);
        const auto& shot = mat.prepared;
        items.push_back({shot->candidateId, shot->attack, shot->impactFrame, shot->leadFrames, shot->pcm,
                         shot->sampleRate, shot->plan, shot->imprintReport});
    }
    const auto res = d2::rendering::exportKit(utf8ToPath(outStr), items, fmt,
                                              inf.contentFingerprint, macros, false);
    return res.allVerified ? 0 : 1;
}

int cmdResynth(const std::vector<std::string>& args) {
    const auto srcList = getOpts(args, "--source");
    const std::string tgtStr = getOpt(args, "--target");
    const std::string outStr = getOpt(args, "--out");
    const double fidelity = d2::rendering::validateFidelity(
        parseStrictDouble(getOpt(args, "--fidelity", "0.7"), "--fidelity"));
    if (srcList.empty() || tgtStr.empty() || outStr.empty()) {
        std::cerr << "Usage: drumulizer-lab resynth --source <wav> [--source <wav> ...] "
                     "--target <wav> --out <dir> [--fidelity 0..1]\n";
        return 2;
    }

    const d2::io::WavSourceReader tgtReader(utf8ToPath(tgtStr), d2::core::Role::Target);
    d2::app::PreparationService prep;
    const auto targetPtr = prep.target(tgtReader);
    const auto &targetAnalysis = *targetPtr;
    const auto macros = parseMacrosFromArgs(args);
    const auto asmVer = parseAssemblyOpt(args);
    const auto shpVer = parseShapeOpt(args);
    const auto varVer = parseVariationOpt(args);
    const double variety = (varVer == d2::rendering::VariationVersion::OffV0)
                               ? 0.0
                               : parseVarietyOpt(args, 0.5);
    const auto imprint = parseImprintOpt(args, 0.35);
    const std::uint64_t seed = parseStrictU64(getOpt(args, "--seed", "42"), "--seed");

    const bool multiSource = (srcList.size() > 1);
    int fs = 0;
    int primarySourceHz = 0;
    std::vector<std::string> inputFingerprints;
    std::vector<std::unique_ptr<d2::io::WavSourceReader>> readers;
    std::vector<d2::app::PreparationService::Index> indices;
    std::vector<d2::rendering::SourceMaterial> pool;

    for (std::size_t sIdx = 0; sIdx < srcList.size(); ++sIdx) {
        auto srcReader = std::make_unique<d2::io::WavSourceReader>(utf8ToPath(srcList[sIdx]), d2::core::Role::Source);
        if (sIdx == 0) {
            fs = srcReader->info().engineHz;
            primarySourceHz = srcReader->info().sourceHz;
        } else if (srcReader->info().engineHz != fs) {
            throw d2::core::EngineError(
                d2::core::ErrorCode::InvalidPcm,
                "Multiple --source inputs must share the same internal engine sample rate");
        }
        inputFingerprints.push_back(srcReader->info().contentFingerprint);
        d2::analysis::IndexOptions iopts;
        iopts.selection = parseSelectionOpt(args);
        const auto index = prep.scan(*srcReader, iopts);
        const auto& srcIdx = *index;
        for (const auto& c : srcIdx.candidates) {
            auto mat = prep.material(*srcReader, srcIdx, c, macros, nullptr, asmVer, shpVer, imprint);
            if (multiSource)
                mat.candidateId = "s" + std::to_string(sIdx + 1) + "_" + c.id;
            pool.push_back(std::move(mat));
        }
        readers.push_back(std::move(srcReader));
        indices.push_back(index);
    }

    // SOUND-P5.5 A4: Shared lazy Transfer surface-variant provider (same helper as GUI & session restore!)
    d2::rendering::TransferSurfaceProviderFn surfProvider;
    if (!readers.empty() && !indices.empty()) {
        if (!multiSource) {
            surfProvider = prep.makeTransferSurfaceProvider(*readers[0], *indices[0], macros,
                                                            nullptr, asmVer, shpVer, imprint);
        } else {
            surfProvider = [&](const d2::rendering::SourceMaterial& bestMat, int maxVars) {
                for (std::size_t si = 0; si < readers.size(); ++si) {
                    if (bestMat.sourceFingerprint == readers[si]->info().contentFingerprint) {
                        auto fn = prep.makeTransferSurfaceProvider(*readers[si], *indices[si], macros,
                                                                   nullptr, asmVer, shpVer, imprint);
                        auto out = fn(bestMat, maxVars);
                        for (auto& sm : out) {
                            sm.candidateId = "s" + std::to_string(si + 1) + "_" + sm.candidateId;
                        }
                        return out;
                    }
                }
                return std::vector<d2::rendering::SourceMaterial>{};
            };
        }
    }

    const auto res = d2::rendering::renderResynth(targetAnalysis, pool, fs, fidelity, macros,
                                                  nullptr, variety, seed, surfProvider);
    const fs::path outDir = utf8ToPath(outStr);
    fs::create_directories(outDir);
    const d2::core::Frame outFrames =
        (!res.pcm.empty()) ? static_cast<d2::core::Frame>(res.pcm[0].size()) : 0;
    // FIX-05: do NOT write a 0-filled WAV as success when render failed.
    if (res.ok && res.status == d2::core::ErrorCode::Ok && !res.pcm.empty() && !res.pcm[0].empty()) {
        d2::io::writeWavAtomic(outDir / "resynth.wav", res.pcm, fs, d2::io::WavFormat::Float32,
                               false);
    }

    std::ostringstream js;
    js << "{\n";
    js << "  \"schemaVersion\": 2,\n";
    js << "  \"engineRevision\": " << d2::core::json::quote(d2::core::kEngineRevision) << ",\n";
    js << "  \"mode\": \"RESYNTH\",\n";
    js << "  \"inputFingerprint\": " << d2::core::json::quote(inputFingerprints.front()) << ",\n";
    js << "  \"inputFingerprints\": [";
    for (std::size_t i = 0; i < inputFingerprints.size(); ++i) {
        js << d2::core::json::quote(inputFingerprints[i])
           << (i + 1 < inputFingerprints.size() ? ", " : "");
    }
    js << "],\n";
    js << "  \"targetFingerprint\": " << d2::core::json::quote(targetAnalysis.contentFingerprint)
       << ",\n";
    js << "  \"role\": \"RESYNTH\",\n";
    js << "  \"firstFrame\": 0,\n";
    js << "  \"endFrame\": " << outFrames << ",\n";
    js << "  \"targetDurationFrames\": " << targetAnalysis.durationFrames << ",\n";
    js << "  \"sourceHz\": " << primarySourceHz << ",\n";
    js << "  \"targetHz\": " << targetAnalysis.engineHz << ",\n";
    js << "  \"engineHz\": " << fs << ",\n";
    js << "  \"channels\": " << res.pcm.size() << ",\n";
    js << "  \"fidelity\": " << d2::core::json::number(fidelity) << ",\n";
    js << "  \"variationVersion\": "
       << d2::core::json::quote(std::string(d2::rendering::variationVersionString(varVer))) << ",\n";
    js << "  \"variety\": " << d2::core::json::number(variety) << ",\n";
    js << "  \"imprintVersion\": "
       << d2::core::json::quote(std::string(d2::rendering::imprintVersionString(imprint.version))) << ",\n";
    js << "  \"imprint\": " << d2::core::json::number(imprint.amount) << ",\n";
    js << "  \"eventCount\": " << res.placements.size() << ",\n";
    js << "  \"peak\": " << d2::core::json::number(res.peak) << ",\n";
    js << "  \"assemblyVersion\": "
       << d2::core::json::quote(std::string(d2::rendering::assemblyVersionString(asmVer))) << ",\n";
    js << "  \"shapeVersion\": "
       << d2::core::json::quote(std::string(d2::rendering::shapeVersionString(shpVer))) << ",\n";
    js << "  \"status\": " << d2::core::json::quote(d2::core::errorCodeString(res.status)) << ",\n";
    js << "  \"placements\": [\n";
    for (std::size_t i = 0; i < res.placements.size(); ++i) {
        const auto& pl = res.placements[i];
        js << "    {\"targetOnsetFrame\": " << pl.targetOnsetFrame
           << ", \"outputOnsetFrame\": " << pl.outputOnsetFrame
           << ", \"bestCandidateId\": " << d2::core::json::quote(pl.bestCandidateId)
           << ", \"bestPlanId\": " << d2::core::json::quote(pl.bestPlanId)
           << ", \"bestMatchError\": " << d2::core::json::number(pl.bestMatchError)
           << ", \"candidateId\": " << d2::core::json::quote(pl.chosenCandidateId)
           << ", \"planId\": " << d2::core::json::quote(pl.chosenPlanId)
           << ", \"matchError\": " << d2::core::json::number(pl.matchError)
           << ", \"strength\": " << d2::core::json::number(pl.appliedStrength)
           << ", \"commonMs\": " << pl.distance.commonMs << ", \"minCorrectionDb\": " << pl.minDb
           << ", \"maxCorrectionDb\": " << pl.maxDb;
        const char *names[] = {"bandDistance", "attackDistance", "decayDistance", "envelopeDistance"};
        for (int k = 0; k < 4; ++k)
            js << ", \"" << names[k] << "\": "
               << (pl.distance.valid[k] ? d2::core::json::number(pl.distance.terms[k]) : "null");
        js << ", \"targetDecayMeasured\": [";
        for (int k = 0; k < 4; ++k)
            js << (k ? "," : "") << (pl.targetBandDecayMeasured[k] ? "true" : "false");
        const auto& ir = pl.imprintReport;
        js << "], \"imprint\": {\"version\": " << d2::core::json::quote(ir.imprintVersion)
           << ", \"amount\": " << d2::core::json::number(ir.amount)
           << ", \"envelopeDonorId\": "
           << (ir.envelopeDonor.has_value() ? d2::core::json::quote(ir.envelopeDonor->candidateId) : "null")
           << ", \"fillDonorId\": "
           << (ir.fillDonor.has_value() ? d2::core::json::quote(ir.fillDonor->candidateId) : "null")
           << ", \"lowDonorId\": "
           << (ir.lowDonor.has_value() ? d2::core::json::quote(ir.lowDonor->candidateId) : "null")
           << ", \"lowFillApplied\": " << (ir.lowFillApplied ? "true" : "false")
           << ", \"lowOmittedReason\": " << d2::core::json::quote(ir.lowOmittedReason)
           << ", \"filledErbCount\": " << ir.filledErbBands.size()
           << ", \"deficitBefore\": " << d2::core::json::number(ir.deficitBefore)
           << ", \"deficitAfter\": " << d2::core::json::number(ir.deficitAfter)
           << ", \"omittedReason\": " << d2::core::json::quote(ir.omittedReason)
           << "}}" << (i + 1 < res.placements.size() ? "," : "") << "\n";
    }
    js << "  ]\n}\n";
    writeTextFile(outDir / "resynth.json", js.str());
    return res.ok && res.status == d2::core::ErrorCode::Ok ? 0 : 1;
}

int runCli(const std::vector<std::string>& args) {
    if (args.empty() || args[0] == "--help" || args[0] == "-h" || args[0] == "help") {
        printUsage();
        return args.empty() ? 2 : 0;
    }
    const std::string& cmd = args[0];
    if (cmd == "loop") return cmdLoop(args);
    if (cmd == "render-session") return cmdRenderSession(args);
    if (cmd == "flux-compare") return cmdFluxCompare(args);
    if (cmd == "inspect") return cmdInspect(args);
    if (cmd == "compare") return cmdCompare(args);
    if (cmd == "bench") return cmdBench(args);
    if (cmd == "export-kit") return cmdExportKit(args);
    if (cmd == "resynth") return cmdResynth(args);
    std::cerr << "Unknown command: " << cmd << "\n";
    return 2;
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) try {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        const fs::path p(argv[i]);
        args.push_back(pathToUtf8(p));
    }
    return runCli(args);
} catch (const d2::core::EngineError& e) {
    std::cerr << d2::core::errorCodeString(e.code()) << ": " << e.what() << "\n";
    return (e.code() == d2::core::ErrorCode::FidelityInvalid ||
            e.code() == d2::core::ErrorCode::TimingInvalid ||
            e.code() == d2::core::ErrorCode::InputInvalid)
               ? 2
               : 1;
} catch (const std::exception& e) {
    std::cerr << "INPUT_INVALID: " << e.what() << "\n";
    return 1;
}
#else
int main(int argc, char** argv) try {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    return runCli(args);
} catch (const d2::core::EngineError& e) {
    std::cerr << d2::core::errorCodeString(e.code()) << ": " << e.what() << "\n";
    return (e.code() == d2::core::ErrorCode::FidelityInvalid ||
            e.code() == d2::core::ErrorCode::TimingInvalid ||
            e.code() == d2::core::ErrorCode::InputInvalid)
               ? 2
               : 1;
} catch (const std::exception& e) {
    std::cerr << "INPUT_INVALID: " << e.what() << "\n";
    return 1;
}
#endif
