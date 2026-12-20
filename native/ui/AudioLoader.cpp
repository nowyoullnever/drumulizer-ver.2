#include "AudioLoader.hpp"
#include "sha256.hpp"

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <memory>
#include <vector>

namespace d2::ui {
namespace {

std::string lowerExt(const std::filesystem::path& p) {
    auto s = p.extension().u8string();
    std::string out(reinterpret_cast<const char*>(s.data()), s.size());
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

juce::File toJuceFile(const std::filesystem::path& p) {
    const auto u8 = p.u8string();
    return juce::File(juce::String::fromUTF8(reinterpret_cast<const char*>(u8.data()),
                                             static_cast<int>(u8.size())));
}

std::string sha256OfFile(const std::filesystem::path& path, core::CancelToken* cancel) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw core::EngineError(core::ErrorCode::NotFound, "Cannot open file for hashing");
    core::Sha256 h;
    std::vector<std::uint8_t> buf(65536);
    while (in) {
        if (cancel) cancel->throwIfCancelled();
        in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
        const auto got = static_cast<std::size_t>(in.gcount());
        if (got > 0) h.update(buf.data(), got);
    }
    return core::Sha256::toHex(h.finalize());
}

juce::AudioFormatManager& formatManager() {
    static juce::AudioFormatManager mgr;
    static const bool initialized = [&] {
        mgr.registerBasicFormats(); // WAV, AIFF, FLAC, OGG, MP3
        return true;
    }();
    (void)initialized;
    return mgr;
}

} // namespace

bool inspectAudioMetadata(const std::filesystem::path& path, int& outHz, int& outChannels,
                          core::Frame& outTotalFrames, std::string& outFormatLabel,
                          std::string& outError) {
    try {
        if (!std::filesystem::exists(path)) {
            outError = "File does not exist";
            return false;
        }
        const auto ext = lowerExt(path);
        if (ext == ".wav" || ext == ".wave") {
            const auto inf = io::WavSourceReader::inspectHeader(path, core::Role::Source);
            outHz = inf.sourceHz;
            outChannels = inf.channels;
            outTotalFrames = inf.totalSourceFrames;
            outFormatLabel = "WAV";
            return true;
        }
        auto* reader = formatManager().createReaderFor(toJuceFile(path));
        if (!reader) {
            outError = "Unsupported or corrupted audio file: " + ext;
            return false;
        }
        std::unique_ptr<juce::AudioFormatReader> guard(reader);
        outHz = static_cast<int>(guard->sampleRate);
        outChannels = static_cast<int>(guard->numChannels);
        outTotalFrames = static_cast<core::Frame>(guard->lengthInSamples);
        outFormatLabel = guard->getFormatName().toStdString();
        return outHz > 0 && outChannels > 0 && outTotalFrames > 0;
    } catch (const std::exception& e) {
        outError = e.what();
        return false;
    }
}

LoadedAudio loadAudioFile(const std::filesystem::path& path, core::Role role,
                          core::Frame firstFrame, core::Frame endFrame,
                          core::CancelToken* cancel) {
    if (!std::filesystem::exists(path)) {
        throw core::EngineError(core::ErrorCode::NotFound, "Audio file not found");
    }
    LoadedAudio out;
    const auto fn = path.filename().u8string();
    out.displayName.assign(reinterpret_cast<const char*>(fn.data()), fn.size());

    const auto ext = lowerExt(path);
    if (ext == ".wav" || ext == ".wave") {
        // Streaming zero-bloat native WAV path (10-min stereo stays ~14 MiB peak WS).
        io::ReadOptions ro;
        ro.firstFrame = firstFrame;
        ro.endFrame = endFrame;
        auto wr = std::make_shared<io::WavSourceReader>(path, role, ro, cancel);
        out.sourceHz = wr->info().sourceHz;
        out.channels = wr->info().channels;
        out.totalFrames = wr->info().totalSourceFrames;
        out.selectedFirstFrame = wr->info().firstSourceFrame;
        out.selectedEndFrame = wr->info().endSourceFrame;
        out.formatLabel = "WAV";
        out.reader = std::move(wr);
        return out;
    }

    // MP3 / FLAC / AIFF / OGG via JUCE AudioFormatManager (100% offline local decoding).
    std::unique_ptr<juce::AudioFormatReader> reader(formatManager().createReaderFor(toJuceFile(path)));
    if (!reader) {
        throw core::EngineError(core::ErrorCode::UnsupportedFormat,
                                "Unsupported or corrupted audio file: " + ext);
    }

    const int srcHz = static_cast<int>(reader->sampleRate);
    const int srcCh = std::clamp(static_cast<int>(reader->numChannels), 1, 2);
    const core::Frame total = static_cast<core::Frame>(reader->lengthInSamples);
    if (srcHz < 8000 || total <= 0) {
        throw core::EngineError(core::ErrorCode::InvalidPcm, "Invalid sample rate or empty file");
    }

    const core::Frame f0 = std::max<core::Frame>(0, firstFrame);
    const core::Frame f1 = (endFrame < 0) ? total : std::min<core::Frame>(total, endFrame);
    const auto dec = core::decideRange(role, srcHz, total, f0, f1);
    if (dec == core::RangeDecision::TooShort) {
        throw core::EngineError(core::ErrorCode::TooShort, "Selected audio range is too short");
    }
    if (dec == core::RangeDecision::SelectRange) {
        throw core::EngineError(core::ErrorCode::RangeRequired,
                                "Audio exceeds max duration; select a shorter range");
    }
    if (dec == core::RangeDecision::Invalid) {
        throw core::EngineError(core::ErrorCode::InputInvalid, "Invalid audio range");
    }

    const std::string fp = sha256OfFile(path, cancel);
    const core::Frame count = f1 - f0;
    drum::Channels pcm(static_cast<std::size_t>(srcCh),
                       drum::Signal(static_cast<std::size_t>(count), 0.0));

    constexpr int kChunk = 32768;
    juce::AudioBuffer<float> tmp(srcCh, kChunk);
    for (core::Frame off = 0; off < count; off += kChunk) {
        if (cancel) cancel->throwIfCancelled();
        const int take = static_cast<int>(std::min<core::Frame>(kChunk, count - off));
        if (!reader->read(&tmp, 0, take, f0 + off, true, srcCh > 1))
            throw core::EngineError(core::ErrorCode::ReadShort, "Short compressed audio read");
        for (int c = 0; c < srcCh; ++c) {
            const float* src = tmp.getReadPointer(c);
            for (int i = 0; i < take; ++i) {
                const float v = src[i];
                pcm[static_cast<std::size_t>(c)][static_cast<std::size_t>(off + i)] =
                    std::isfinite(v) ? static_cast<double>(v) : 0.0;
            }
        }
    }

    out.sourceHz = srcHz;
    out.channels = srcCh;
    out.totalFrames = total;
    out.selectedFirstFrame = f0;
    out.selectedEndFrame = f1;
    out.formatLabel = reader->getFormatName().toStdString();
    out.reader =
        std::make_shared<io::MemorySourceReader>(std::move(pcm), srcHz, role, fp, io::ReadOptions{}, f0);
    return out;
}

PeakOverview buildFilePeakOverview(const std::filesystem::path& path, int bins,
                                   core::CancelToken* cancel) {
    PeakOverview ov;
    bins = std::clamp(bins, 64, 4096);
    std::unique_ptr<juce::AudioFormatReader> reader(formatManager().createReaderFor(toJuceFile(path)));
    if (!reader) return ov;

    const core::Frame total = static_cast<core::Frame>(reader->lengthInSamples);
    const int ch = std::clamp(static_cast<int>(reader->numChannels), 1, 2);
    ov.sampleRate = static_cast<int>(reader->sampleRate);
    ov.totalFrames = total;
    ov.bins = bins;
    ov.mins.assign(static_cast<std::size_t>(bins), 0.0f);
    ov.maxs.assign(static_cast<std::size_t>(bins), 0.0f);
    if (total <= 0 || ov.sampleRate <= 0) return ov;

    constexpr int kChunk = 32768;
    juce::AudioBuffer<float> tmp(ch, kChunk);
    for (core::Frame off = 0; off < total; off += kChunk) {
        if (cancel) cancel->throwIfCancelled();
        const int take = static_cast<int>(std::min<core::Frame>(kChunk, total - off));
        reader->read(&tmp, 0, take, off, true, ch > 1);
        for (int i = 0; i < take; ++i) {
            const core::Frame f = off + i;
            const int b = std::clamp(static_cast<int>((static_cast<double>(f) * bins) /
                                                      static_cast<double>(total)),
                                     0, bins - 1);
            float mn = ov.mins[static_cast<std::size_t>(b)];
            float mx = ov.maxs[static_cast<std::size_t>(b)];
            for (int c = 0; c < ch; ++c) {
                const float v = tmp.getSample(c, i);
                if (std::isfinite(v)) {
                    mn = std::min(mn, v);
                    mx = std::max(mx, v);
                }
            }
            ov.mins[static_cast<std::size_t>(b)] = mn;
            ov.maxs[static_cast<std::size_t>(b)] = mx;
        }
    }
    return ov;
}

drum::Channels readPreviewSlice(const std::filesystem::path& path, core::Frame firstFrame,
                                core::Frame endFrame, int& outSampleRate,
                                core::CancelToken* cancel) {
    drum::Channels out;
    outSampleRate = 48000;
    std::unique_ptr<juce::AudioFormatReader> reader(formatManager().createReaderFor(toJuceFile(path)));
    if (!reader) return out;
    outSampleRate = static_cast<int>(reader->sampleRate);
    const core::Frame total = static_cast<core::Frame>(reader->lengthInSamples);
    const int ch = std::clamp(static_cast<int>(reader->numChannels), 1, 2);
    const core::Frame f0 = std::clamp<core::Frame>(firstFrame, 0, total);
    const core::Frame f1 = std::clamp<core::Frame>(endFrame, f0, total);
    // Cap preview slice strictly at 10 seconds so preview stays responsive and low-RAM.
    const core::Frame maxSlice = static_cast<core::Frame>(std::max(1, outSampleRate)) * 10;
    const core::Frame takeTotal = std::min(f1 - f0, maxSlice);
    if (takeTotal <= 0) return out;

    out.assign(static_cast<std::size_t>(ch), drum::Signal(static_cast<std::size_t>(takeTotal), 0.0));
    constexpr int kChunk = 16384;
    juce::AudioBuffer<float> tmp(ch, kChunk);
    for (core::Frame off = 0; off < takeTotal; off += kChunk) {
        if (cancel) cancel->throwIfCancelled();
        const int take = static_cast<int>(std::min<core::Frame>(kChunk, takeTotal - off));
        reader->read(&tmp, 0, take, f0 + off, true, ch > 1);
        for (int c = 0; c < ch; ++c) {
            const float* src = tmp.getReadPointer(c);
            for (int i = 0; i < take; ++i) {
                const float v = src[i];
                out[static_cast<std::size_t>(c)][static_cast<std::size_t>(off + i)] =
                    std::isfinite(v) ? static_cast<double>(v) : 0.0;
            }
        }
    }
    return out;
}

} // namespace d2::ui
