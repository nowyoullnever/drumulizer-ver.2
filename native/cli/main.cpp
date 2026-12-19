#include "analysis.hpp"
#include "core.hpp"
#include "json.hpp"
#include "rendering.hpp"
#include "wav.hpp"

#include <algorithm>
#include <array>
#include <chrono>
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

std::string getOpt(const std::vector<std::string>& args, const std::string& flag,
                   const std::string& fallback = "") {
    for (std::size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] == flag) return args[i + 1];
    }
    return fallback;
}

std::vector<std::string> getOpts(const std::vector<std::string>& args, const std::string& flag) {
    std::vector<std::string> out;
    for (std::size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] == flag) out.push_back(args[i + 1]);
    }
    return out;
}

void writeTextFile(const fs::path& path, const std::string& text) {
    if (!path.parent_path().empty()) fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) throw d2::core::EngineError(d2::core::ErrorCode::ExportIo, "Cannot write output file");
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!out) throw d2::core::EngineError(d2::core::ErrorCode::ExportIo, "Failed writing output file");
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
    if (!sensStr.empty()) io.sensitivity = std::stod(sensStr);

    const d2::io::WavSourceReader reader(utf8ToPath(srcStr), d2::core::Role::Source, ro);
    const auto idx = d2::analysis::scanSource(reader, io);
    const auto& inf = reader.info();

    std::ostringstream js;
    js << "{\n";
    js << "  \"schemaVersion\": " << d2::core::kSchemaVersion << ",\n";
    js << "  \"engineRevision\": " << d2::core::json::quote(d2::core::kEngineRevision) << ",\n";
    js << "  \"analysisVersion\": " << d2::core::json::quote(d2::core::kAnalysisVersion) << ",\n";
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
    js << "  \"scanMs\": " << d2::core::json::number(idx.scanMs) << ",\n";
    js << "  \"shortlistMs\": " << d2::core::json::number(idx.shortlistMs) << ",\n";
    js << "  \"parameters\": {\"sensitivity\": " << d2::core::json::number(io.sensitivity)
       << ", \"regions\": " << io.regions << "},\n";
    js << "  \"status\": " << d2::core::json::quote(idx.silent ? "SILENT" : "OK") << ",\n";
    js << "  \"candidates\": [\n";
    for (std::size_t i = 0; i < idx.candidates.size(); ++i) {
        const auto& c = idx.candidates[i];
        js << "    {\n";
        js << "      \"id\": " << d2::core::json::quote(c.id) << ",\n";
        js << "      \"kind\": " << d2::core::json::quote(c.attack ? "attack" : "sustained") << ",\n";
        js << "      \"binIndex\": " << c.binIndex << ",\n";
        js << "      \"binStartFrame\": " << c.binStartFrame << ",\n";
        js << "      \"impactFrame\": " << c.impactFrame << ",\n";
        js << "      \"score\": " << d2::core::json::number(c.score) << ",\n";
        js << "      \"centroidHz\": " << d2::core::json::number(c.timbre.spectralCentroidHz) << ",\n";
        js << "      \"flatness\": " << d2::core::json::number(c.timbre.spectralFlatness) << "\n";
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
    if (auto s = getOpt(args, "--identity"); !s.empty()) p.identity = std::stod(s);
    if (auto s = getOpt(args, "--punch"); !s.empty()) p.punch = std::stod(s);
    if (auto s = getOpt(args, "--decay"); !s.empty()) p.decay = std::stod(s);

    const d2::io::WavSourceReader reader(utf8ToPath(srcStr), d2::core::Role::Source);
    const auto idx = d2::analysis::scanSource(reader);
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

    // Deterministic blind ordering map seeded by contentFingerprint + candidateId (CL-02).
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
    const int repeat = std::max(1, std::stoi(getOpt(args, "--repeat", "3")));
    if (srcStr.empty() || outStr.empty()) {
        std::cerr << "Usage: drumulizer-lab bench --source <wav> --repeat <N> --out <metrics.json>\n";
        return 2;
    }

    const fs::path srcPath = utf8ToPath(srcStr);
    std::vector<double> loadMs, scanMs, shortlistMs, stnMs, previewMs, totalMs;
    std::size_t lastCands = 0;
    std::size_t lastProbes = 0;
    d2::io::SourceInfo lastInfo;

    for (int r = 0; r < repeat; ++r) {
        const auto t0 = Clock::now();
        d2::io::WavSourceReader reader(srcPath, d2::core::Role::Source);
        const auto t1 = Clock::now();
        const auto idx = d2::analysis::scanSource(reader);
        const auto t2 = Clock::now();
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
        (void)t2;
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
    const auto idx = d2::analysis::scanSource(reader);
    const auto& inf = reader.info();
    d2::rendering::MacroSettings macros;

    std::vector<d2::rendering::KitExportItem> items;
    items.reserve(idx.candidates.size());
    for (const auto& c : idx.candidates) {
        const auto win = d2::analysis::gatherWindow(
            reader, idx.probes[static_cast<std::size_t>(c.binIndex)], c.attack);
        const auto parts = d2::core::ref::split(win.pcm, inf.engineHz);
        auto rendered = d2::rendering::renderMaterial(win, parts, inf.engineHz, macros);
        items.push_back({c.id, c.attack, win.base + win.hit, inf.engineHz / 500, std::move(rendered),
                         inf.engineHz});
    }
    const auto res = d2::rendering::exportKit(utf8ToPath(outStr), items, fmt,
                                              inf.contentFingerprint, macros);
    return res.allVerified ? 0 : 1;
}

int cmdResynth(const std::vector<std::string>& args) {
    const auto srcList = getOpts(args, "--source");
    const std::string tgtStr = getOpt(args, "--target");
    const std::string outStr = getOpt(args, "--out");
    const double fidelity = std::stod(getOpt(args, "--fidelity", "0.7"));
    if (srcList.empty() || tgtStr.empty() || outStr.empty()) {
        std::cerr << "Usage: drumulizer-lab resynth --source <wav> [--source <wav> ...] "
                     "--target <wav> --out <dir> [--fidelity 0..1]\n";
        return 2;
    }

    const d2::io::WavSourceReader tgtReader(utf8ToPath(tgtStr), d2::core::Role::Target);
    const auto targetAnalysis = d2::analysis::analyzeTarget(tgtReader);

    const bool multiSource = (srcList.size() > 1);
    int fs = 0;
    int primarySourceHz = 0;
    std::vector<std::string> inputFingerprints;
    std::vector<d2::rendering::SourceMaterial> pool;

    for (std::size_t sIdx = 0; sIdx < srcList.size(); ++sIdx) {
        const d2::io::WavSourceReader srcReader(utf8ToPath(srcList[sIdx]), d2::core::Role::Source);
        if (sIdx == 0) {
            fs = srcReader.info().engineHz;
            primarySourceHz = srcReader.info().sourceHz;
        } else if (srcReader.info().engineHz != fs) {
            throw d2::core::EngineError(
                d2::core::ErrorCode::InvalidPcm,
                "Multiple --source inputs must share the same internal engine sample rate");
        }
        inputFingerprints.push_back(srcReader.info().contentFingerprint);
        const auto srcIdx = d2::analysis::scanSource(srcReader);
        for (const auto& c : srcIdx.candidates) {
            const auto win = d2::analysis::gatherWindow(
                srcReader, srcIdx.probes[static_cast<std::size_t>(c.binIndex)], c.attack);
            auto parts = d2::core::ref::split(win.pcm, fs);
            d2::rendering::SourceMaterial mat;
            mat.candidateId =
                multiSource ? ("s" + std::to_string(sIdx + 1) + ":" + c.id) : c.id;
            mat.impactFrame = win.base + win.hit;
            mat.localHit = win.hit;
            mat.parts = std::move(parts);
            mat.timbre = c.timbre;
            mat.silent = false;
            pool.push_back(std::move(mat));
        }
    }

    d2::rendering::MacroSettings macros;
    const auto res = d2::rendering::renderResynth(targetAnalysis, pool, fs, fidelity, macros);
    const fs::path outDir = utf8ToPath(outStr);
    fs::create_directories(outDir);
    const d2::core::Frame outFrames =
        (!res.pcm.empty()) ? static_cast<d2::core::Frame>(res.pcm[0].size()) : 0;
    if (!res.pcm.empty() && !res.pcm[0].empty()) {
        d2::io::writeWavAtomic(outDir / "resynth.wav", res.pcm, fs, d2::io::WavFormat::Float32,
                               false);
    }

    std::ostringstream js;
    js << "{\n";
    js << "  \"schemaVersion\": " << d2::core::kSchemaVersion << ",\n";
    js << "  \"engineRevision\": " << d2::core::json::quote(d2::core::kEngineRevision) << ",\n";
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
    js << "  \"eventCount\": " << res.placements.size() << ",\n";
    js << "  \"peak\": " << d2::core::json::number(res.peak) << ",\n";
    js << "  \"status\": " << d2::core::json::quote(d2::core::errorCodeString(res.status)) << ",\n";
    js << "  \"placements\": [\n";
    for (std::size_t i = 0; i < res.placements.size(); ++i) {
        const auto& pl = res.placements[i];
        js << "    {\"onsetFrame\": " << pl.targetOnsetFrame
           << ", \"candidateId\": " << d2::core::json::quote(pl.chosenCandidateId)
           << ", \"matchError\": " << d2::core::json::number(pl.matchError)
           << ", \"strength\": " << d2::core::json::number(pl.appliedStrength) << "}"
           << (i + 1 < res.placements.size() ? "," : "") << "\n";
    }
    js << "  ]\n}\n";
    writeTextFile(outDir / "resynth.json", js.str());
    return res.ok ? 0 : 1;
}

int runCli(const std::vector<std::string>& args) {
    if (args.empty()) {
        std::cerr << "Usage: drumulizer-lab <inspect|compare|bench|export-kit|resynth> ...\n";
        return 2;
    }
    const std::string& cmd = args[0];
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
    return 1;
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
    return 1;
} catch (const std::exception& e) {
    std::cerr << "INPUT_INVALID: " << e.what() << "\n";
    return 1;
}
#endif
