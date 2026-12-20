#include "wav.hpp"
#include "sha256.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <numbers>
#include <random>

namespace d2::io {
namespace {

using core::EngineError;
using core::ErrorCode;
using core::Frame;

std::uint16_t readU16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>(p[0]) | (static_cast<std::uint16_t>(p[1]) << 8);
}

std::uint32_t readU32(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

void writeU16(std::uint8_t* p, std::uint16_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v & 0xffu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xffu);
}

void writeU32(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v & 0xffu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xffu);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xffu);
    p[3] = static_cast<std::uint8_t>((v >> 24) & 0xffu);
}

struct ParsedWavHeader {
    std::uint16_t audioFormat = 0; // 1 = PCM, 3 = IEEE Float, 0xFFFE = Extensible
    std::uint16_t channels = 0;
    std::uint32_t sampleRate = 0;
    std::uint16_t bitsPerSample = 0;
    std::uint16_t blockAlign = 0;
    std::uint64_t dataOffset = 0;
    std::uint64_t dataBytes = 0;
    WavFormat format = WavFormat::Float32;
    Frame totalFrames = 0;
};

ParsedWavHeader parseWavHeader(std::ifstream& file) {
    file.seekg(0, std::ios::end);
    const std::streamoff fileSizeOff = file.tellg();
    if (fileSizeOff < 12) {
        throw EngineError(ErrorCode::UnsupportedFormat, "File too small to be a WAV file");
    }
    const std::uint64_t fileSize = static_cast<std::uint64_t>(fileSizeOff);
    file.seekg(0, std::ios::beg);

    std::uint8_t riff[12]{};
    file.read(reinterpret_cast<char*>(riff), 12);
    if (!file || std::memcmp(riff, "RIFF", 4) != 0 || std::memcmp(riff + 8, "WAVE", 4) != 0) {
        throw EngineError(ErrorCode::UnsupportedFormat, "Not a RIFF/WAVE file");
    }

    ParsedWavHeader hdr;
    bool hasFmt = false;
    bool hasData = false;
    std::uint64_t offset = 12;

    while (offset + 8 <= fileSize) {
        file.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
        std::uint8_t chHdr[8]{};
        file.read(reinterpret_cast<char*>(chHdr), 8);
        if (!file) break;
        const std::uint32_t chunkSize = readU32(chHdr + 4);
        const std::uint64_t payloadOffset = offset + 8;
        if (payloadOffset + chunkSize > fileSize) {
            throw EngineError(ErrorCode::UnsupportedFormat, "Truncated WAV chunk");
        }

        if (std::memcmp(chHdr, "fmt ", 4) == 0) {
            if (chunkSize < 16) {
                throw EngineError(ErrorCode::UnsupportedFormat, "Invalid fmt chunk size");
            }
            std::vector<std::uint8_t> fmt(chunkSize);
            file.read(reinterpret_cast<char*>(fmt.data()), static_cast<std::streamsize>(chunkSize));
            if (!file) throw EngineError(ErrorCode::ReadShort, "Short read on fmt chunk");

            hdr.audioFormat = readU16(fmt.data());
            hdr.channels = readU16(fmt.data() + 2);
            hdr.sampleRate = readU32(fmt.data() + 4);
            hdr.blockAlign = readU16(fmt.data() + 12);
            hdr.bitsPerSample = readU16(fmt.data() + 14);

            if (hdr.audioFormat == 0xFFFEu && chunkSize >= 40) {
                const std::uint16_t subFormat = readU16(fmt.data() + 24);
                hdr.audioFormat = subFormat;
            }
            hasFmt = true;
        } else if (std::memcmp(chHdr, "data", 4) == 0) {
            hdr.dataOffset = payloadOffset;
            hdr.dataBytes = chunkSize;
            hasData = true;
        }

        offset = payloadOffset + chunkSize + (chunkSize & 1u);
    }

    if (!hasFmt || !hasData) {
        throw EngineError(ErrorCode::UnsupportedFormat, "Missing fmt or data chunk");
    }
    if (hdr.channels < 1 || hdr.channels > 2) {
        throw EngineError(ErrorCode::UnsupportedFormat, "Only mono and stereo WAV supported");
    }
    if (hdr.sampleRate < 1 || hdr.sampleRate > 768000) {
        throw EngineError(ErrorCode::UnsupportedFormat, "Unsupported sample rate");
    }
    if (hdr.audioFormat == 1 && hdr.bitsPerSample == 16) {
        hdr.format = WavFormat::Pcm16;
    } else if (hdr.audioFormat == 1 && hdr.bitsPerSample == 24) {
        hdr.format = WavFormat::Pcm24;
    } else if (hdr.audioFormat == 3 && hdr.bitsPerSample == 32) {
        hdr.format = WavFormat::Float32;
    } else {
        throw EngineError(ErrorCode::UnsupportedFormat,
                          "Only PCM16, PCM24, and IEEE float32 WAV supported");
    }
    const std::uint32_t expectedAlign =
        static_cast<std::uint32_t>(hdr.channels) * (hdr.bitsPerSample / 8u);
    if (hdr.blockAlign != expectedAlign || expectedAlign == 0) {
        throw EngineError(ErrorCode::UnsupportedFormat, "Invalid blockAlign in WAV header");
    }
    if (hdr.dataBytes % expectedAlign != 0) {
        throw EngineError(ErrorCode::UnsupportedFormat, "Misaligned WAV data size");
    }
    hdr.totalFrames = static_cast<Frame>(hdr.dataBytes / expectedAlign);
    return hdr;
}

double decodeSample(const std::uint8_t* p, WavFormat fmt) {
    switch (fmt) {
    case WavFormat::Pcm16: {
        const std::int16_t s = static_cast<std::int16_t>(readU16(p));
        return static_cast<double>(s) / 32768.0;
    }
    case WavFormat::Pcm24: {
        std::int32_t v = static_cast<std::int32_t>(p[0]) |
                         (static_cast<std::int32_t>(p[1]) << 8) |
                         (static_cast<std::int32_t>(p[2]) << 16);
        if (v & 0x800000) v |= ~0xFFFFFF;
        return static_cast<double>(v) / 8388608.0;
    }
    case WavFormat::Float32: {
        float f = 0.0f;
        std::memcpy(&f, p, sizeof(float));
        return static_cast<double>(f);
    }
    }
    return 0.0;
}

std::string hashPcm(const drum::Channels& pcm) {
    core::Sha256 h;
    const std::uint32_t ch = static_cast<std::uint32_t>(pcm.size());
    h.update(reinterpret_cast<const std::uint8_t*>(&ch), sizeof(ch));
    for (const auto& channel : pcm) {
        const std::uint64_t len = static_cast<std::uint64_t>(channel.size());
        h.update(reinterpret_cast<const std::uint8_t*>(&len), sizeof(len));
        h.update(reinterpret_cast<const std::uint8_t*>(channel.data()),
                 channel.size() * sizeof(double));
    }
    return core::Sha256::toHex(h.finalize());
}

void validateAndMaybeAttenuate(drum::Channels& pcm, bool allowAttenuation, double& outPeak,
                               double& outGain) {
    double peak = 0.0;
    for (const auto& ch : pcm) {
        for (double v : ch) {
            if (!std::isfinite(v)) {
                throw EngineError(ErrorCode::InvalidPcm, "Non-finite PCM sample detected");
            }
            peak = std::max(peak, std::abs(v));
        }
    }
    outPeak = peak;
    outGain = 1.0;
    if (peak > 1.0) {
        if (!allowAttenuation) {
            throw EngineError(ErrorCode::PeakOverRange,
                              "PCM peak exceeds 1.0 and common attenuation is disabled");
        }
        outGain = 1.0 / peak;
        for (auto& ch : pcm) {
            for (double& v : ch) v *= outGain;
        }
    }
}

double besselI0(double x) {
    double sum = 1.0;
    double term = 1.0;
    const double xx = (x * x) * 0.25;
    for (int k = 1; k < 25; ++k) {
        term *= xx / (static_cast<double>(k) * static_cast<double>(k));
        sum += term;
        if (term < 1e-14 * sum) break;
    }
    return sum;
}

std::filesystem::path resolveNonCollidingPath(const std::filesystem::path& path) {
    if (!std::filesystem::exists(path)) return path;
    const auto dir = path.parent_path();
    const auto stem = path.stem();
    const auto ext = path.extension();
    for (int idx = 1; idx < 10000; ++idx) {
        auto candidate = dir / (stem.wstring() + L"-" + std::to_wstring(idx) + ext.wstring());
        if (!std::filesystem::exists(candidate)) return candidate;
    }
    throw EngineError(ErrorCode::ExportIo, "Too many colliding output files");
}

} // namespace

drum::Channels resampleWindowedSinc(const drum::Channels& input, int sourceHz, int targetHz) {
    if (input.empty()) throw EngineError(ErrorCode::InputInvalid, "Empty channels for resample");
    if (sourceHz <= 0 || targetHz <= 0) {
        throw EngineError(ErrorCode::InputInvalid, "Invalid resample rate");
    }
    if (sourceHz == targetHz) return input;

    const Frame inFrames = static_cast<Frame>(input[0].size());
    const Frame outFrames = core::mapSourceToInternalFrame(inFrames, 0, sourceHz, targetHz);
    if (outFrames <= 0) throw EngineError(ErrorCode::TooShort, "Resampled length is zero");

    const double ratio = static_cast<double>(targetHz) / static_cast<double>(sourceHz);
    const double cutoff = std::min(1.0, ratio) * 0.92;
    constexpr int halfTaps = 16;
    constexpr double beta = 6.0;
    const double denomI0 = besselI0(beta);
    constexpr double pi = std::numbers::pi;

    drum::Channels output(input.size(), drum::Signal(static_cast<std::size_t>(outFrames), 0.0));
    // Zero-phase centered kernel: no net filter delay to shift onsets (IN-04).
    for (Frame o = 0; o < outFrames; ++o) {
        const double srcPos = static_cast<double>(o) / ratio;
        const Frame center = static_cast<Frame>(std::floor(srcPos));
        double weightSum = 0.0;
        std::array<double, halfTaps * 2> weights{};
        for (int k = 0; k < halfTaps * 2; ++k) {
            const Frame srcIdx = center - (halfTaps - 1) + k;
            const double d = srcPos - static_cast<double>(srcIdx);
            const double norm = d / static_cast<double>(halfTaps);
            if (std::abs(norm) >= 1.0) {
                weights[k] = 0.0;
                continue;
            }
            const double x = d * cutoff;
            const double sinc = (std::abs(x) < 1e-12) ? 1.0 : std::sin(pi * x) / (pi * x);
            const double win = besselI0(beta * std::sqrt(std::max(0.0, 1.0 - norm * norm))) / denomI0;
            weights[k] = sinc * win;
            weightSum += weights[k];
        }
        if (std::abs(weightSum) < 1e-12) continue;
        for (std::size_t c = 0; c < input.size(); ++c) {
            double acc = 0.0;
            for (int k = 0; k < halfTaps * 2; ++k) {
                const Frame srcIdx = center - (halfTaps - 1) + k;
                if (srcIdx >= 0 && srcIdx < inFrames) {
                    acc += input[c][static_cast<std::size_t>(srcIdx)] * weights[k];
                }
            }
            output[c][static_cast<std::size_t>(o)] = acc / weightSum;
        }
    }
    return output;
}

MemorySourceReader::MemorySourceReader(drum::Channels pcm, int sourceHz, core::Role role,
                                       std::string fingerprint, const ReadOptions &opts,
                                       Frame decodedOrigin) {
    info_.decodedOrigin = decodedOrigin;
    if (pcm.size() != 1 && pcm.size() != 2) {
        throw EngineError(ErrorCode::UnsupportedFormat, "Only 1 or 2 channels supported");
    }
    const Frame total = static_cast<Frame>(pcm[0].size());
    for (const auto& ch : pcm) {
        if (static_cast<Frame>(ch.size()) != total) {
            throw EngineError(ErrorCode::InputInvalid, "Unequal channel lengths");
        }
    }
    const Frame first = opts.firstFrame;
    const Frame end = (opts.endFrame < 0) ? total : opts.endFrame;
    const auto decision = core::decideRange(role, sourceHz, total, first, end);
    if (decision == core::RangeDecision::SelectRange) {
        throw EngineError(ErrorCode::RangeRequired, "Selected range exceeds duration limit");
    }
    if (decision == core::RangeDecision::TooShort) {
        throw EngineError(ErrorCode::TooShort, "Selected range is shorter than minimum duration");
    }
    if (decision == core::RangeDecision::Invalid) {
        throw EngineError(ErrorCode::InputInvalid, "Invalid source frame range");
    }

    drum::Channels slice(pcm.size(), drum::Signal(static_cast<std::size_t>(end - first)));
    for (std::size_t c = 0; c < pcm.size(); ++c) {
        std::copy_n(pcm[c].begin() + first, end - first, slice[c].begin());
    }

    double peak = 0.0;
    double gain = 1.0;
    validateAndMaybeAttenuate(slice, opts.allowCommonAttenuation, peak, gain);

    const int engineHz = core::selectInternalRate(sourceHz);
    pcm_ = (engineHz != sourceHz) ? resampleWindowedSinc(slice, sourceHz, engineHz) : std::move(slice);
    if (fingerprint.empty()) fingerprint = hashPcm(pcm_);

    info_.contentFingerprint = std::move(fingerprint);
    info_.role = role;
    info_.sourceHz = sourceHz;
    info_.engineHz = engineHz;
    info_.channels = static_cast<int>(pcm_.size());
    info_.totalSourceFrames = total;
    info_.firstSourceFrame = first;
    info_.endSourceFrame = end;
    info_.engineFrames = static_cast<Frame>(pcm_[0].size());
    info_.format = WavFormat::Float32;
    info_.originalPeak = peak;
    info_.commonAttenuation = gain;
}

Frame MemorySourceReader::read(Frame pos, Frame count, drum::Channels& dest, int destOffset) const {
    if (pos < 0 || count < 0 || pos + count > info_.engineFrames) {
        throw EngineError(ErrorCode::ReadShort, "Requested read outside selected range");
    }
    if (dest.size() != pcm_.size()) {
        throw EngineError(ErrorCode::InputInvalid, "Destination channel mismatch");
    }
    for (std::size_t c = 0; c < pcm_.size(); ++c) {
        if (destOffset < 0 || static_cast<Frame>(dest[c].size()) < Frame(destOffset) + count) {
            throw EngineError(ErrorCode::InputInvalid, "Destination buffer too small");
        }
        std::copy_n(pcm_[c].begin() + pos, count, dest[c].begin() + destOffset);
    }
    return count;
}

SourceInfo WavSourceReader::inspectHeader(const std::filesystem::path& path, core::Role role) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw EngineError(ErrorCode::InputInvalid, "Cannot open WAV file");
    const auto hdr = parseWavHeader(file);
    SourceInfo info;
    info.role = role;
    info.sourceHz = static_cast<int>(hdr.sampleRate);
    info.engineHz = core::selectInternalRate(info.sourceHz);
    info.channels = static_cast<int>(hdr.channels);
    info.totalSourceFrames = hdr.totalFrames;
    info.firstSourceFrame = 0;
    info.endSourceFrame = hdr.totalFrames;
    info.engineFrames =
        core::mapSourceToInternalFrame(hdr.totalFrames, 0, info.sourceHz, info.engineHz);
    info.format = hdr.format;
    return info;
}

WavSourceReader::WavSourceReader(const std::filesystem::path& path, core::Role role,
                                 const ReadOptions& opts, core::CancelToken* cancel) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw EngineError(ErrorCode::InputInvalid, "Cannot open WAV file");
    path_ = path;
    lastWrite_ = std::filesystem::last_write_time(path);
    const auto hdr = parseWavHeader(file);

    const Frame first = opts.firstFrame;
    const Frame end = (opts.endFrame < 0) ? hdr.totalFrames : opts.endFrame;
    const auto decision =
        core::decideRange(role, hdr.sampleRate, hdr.totalFrames, first, end);
    if (decision == core::RangeDecision::SelectRange) {
        throw EngineError(ErrorCode::RangeRequired, "Selected range exceeds duration limit");
    }
    if (decision == core::RangeDecision::TooShort) {
        throw EngineError(ErrorCode::TooShort, "Selected range is shorter than minimum duration");
    }
    if (decision == core::RangeDecision::Invalid) {
        throw EngineError(ErrorCode::InputInvalid, "Invalid WAV frame range");
    }

    const Frame framesToRead = end - first;
    const std::size_t bytesPerSample = hdr.bitsPerSample / 8u;
    const std::size_t blockAlign = hdr.blockAlign;
    const std::uint64_t byteStart =
        hdr.dataOffset + static_cast<std::uint64_t>(first) * blockAlign;
    file.seekg(static_cast<std::streamoff>(byteStart), std::ios::beg);

    const int engineHz = core::selectInternalRate(static_cast<int>(hdr.sampleRate));
    const bool needsResample = (engineHz != static_cast<int>(hdr.sampleRate));
    drum::Channels raw;
    if (needsResample) {
        raw.assign(hdr.channels, drum::Signal(static_cast<std::size_t>(framesToRead), 0.0));
    }

    constexpr Frame kChunkFrames = 8192;
    std::vector<std::uint8_t> chunk(static_cast<std::size_t>(kChunkFrames) * blockAlign);
    core::Sha256 hasher;
    double peak = 0.0;

    Frame readSoFar = 0;
    while (readSoFar < framesToRead) {
        if (cancel) cancel->throwIfCancelled();
        const Frame take = std::min(kChunkFrames, framesToRead - readSoFar);
        const std::size_t needBytes = static_cast<std::size_t>(take) * blockAlign;
        file.read(reinterpret_cast<char*>(chunk.data()), static_cast<std::streamsize>(needBytes));
        const std::streamsize got = file.gcount();
        if (got != static_cast<std::streamsize>(needBytes)) {
            throw EngineError(ErrorCode::ReadShort, "Unexpected short read inside WAV data chunk");
        }
        hasher.update(chunk.data(), needBytes);
        for (Frame i = 0; i < take; ++i) {
            const std::uint8_t* framePtr = chunk.data() + static_cast<std::size_t>(i) * blockAlign;
            for (int c = 0; c < hdr.channels; ++c) {
                const double s = decodeSample(framePtr + static_cast<std::size_t>(c) * bytesPerSample,
                                              hdr.format);
                if (!std::isfinite(s)) {
                    throw EngineError(ErrorCode::InvalidPcm, "Non-finite sample in WAV file");
                }
                peak = std::max(peak, std::abs(s));
                if (needsResample) {
                    raw[static_cast<std::size_t>(c)][static_cast<std::size_t>(readSoFar + i)] = s;
                }
            }
        }
        readSoFar += take;
    }

    double gain = 1.0;
    if (peak > 1.0) {
        if (!opts.allowCommonAttenuation) {
            throw EngineError(ErrorCode::PeakOverRange, "WAV sample peak exceeds 1.0");
        }
        gain = 1.0 / peak;
        if (needsResample) {
            for (auto& ch : raw) {
                for (double& v : ch) v *= gain;
            }
        }
    }

    if (cancel) cancel->throwIfCancelled();
    if (needsResample) {
        pcm_ = resampleWindowedSinc(raw, static_cast<int>(hdr.sampleRate), engineHz);
        streaming_ = false;
    } else {
        path_ = path;
        dataOffset_ = byteStart;
        blockAlign_ = hdr.blockAlign;
        bitsPerSample_ = hdr.bitsPerSample;
        streaming_ = true;
    }

    verifyFileStamp();
    info_.contentFingerprint = core::Sha256::toHex(hasher.finalize());
    info_.role = role;
    info_.sourceHz = static_cast<int>(hdr.sampleRate);
    info_.engineHz = engineHz;
    info_.channels = static_cast<int>(hdr.channels);
    info_.totalSourceFrames = hdr.totalFrames;
    info_.firstSourceFrame = first;
    info_.endSourceFrame = end;
    info_.engineFrames = needsResample ? static_cast<Frame>(pcm_[0].size()) : framesToRead;
    info_.format = hdr.format;
    info_.originalPeak = peak;
    info_.commonAttenuation = gain;
}

void WavSourceReader::verifyFileStamp() const {
    std::error_code ec;
    if (std::filesystem::last_write_time(path_, ec) != lastWrite_ || ec)
        throw EngineError(ErrorCode::SourceChanged, "WAV changed since fingerprinting");
}

Frame WavSourceReader::read(Frame pos, Frame count, drum::Channels& dest, int destOffset) const {
    if (pos < 0 || count < 0 || pos + count > info_.engineFrames) {
        throw EngineError(ErrorCode::ReadShort, "Requested read outside selected range");
    }
    if (static_cast<int>(dest.size()) != info_.channels) {
        throw EngineError(ErrorCode::InputInvalid, "Destination channel mismatch");
    }
    for (int c = 0; c < info_.channels; ++c) {
        if (destOffset < 0 ||
            static_cast<Frame>(dest[static_cast<std::size_t>(c)].size()) < Frame(destOffset) + count) {
            throw EngineError(ErrorCode::InputInvalid, "Destination buffer too small");
        }
    }
    if (!streaming_) {
        for (std::size_t c = 0; c < pcm_.size(); ++c) {
            std::copy_n(pcm_[c].begin() + pos, count, dest[c].begin() + destOffset);
        }
        return count;
    }
    if (count == 0) return 0;

    verifyFileStamp();
    std::ifstream file(path_, std::ios::binary);
    if (!file) throw EngineError(ErrorCode::SourceChanged, "Cannot reopen WAV file for streaming read");
    const std::uint64_t seekByte =
        dataOffset_ + static_cast<std::uint64_t>(pos) * static_cast<std::uint64_t>(blockAlign_);
    file.seekg(static_cast<std::streamoff>(seekByte), std::ios::beg);
    const std::size_t needBytes = static_cast<std::size_t>(count) * blockAlign_;
    std::vector<std::uint8_t> buf(needBytes);
    file.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(needBytes));
    if (file.gcount() != static_cast<std::streamsize>(needBytes)) {
        throw EngineError(ErrorCode::ReadShort, "Short read during streaming WAV read");
    }

    verifyFileStamp();
    const std::size_t bytesPerSample = bitsPerSample_ / 8u;
    for (Frame i = 0; i < count; ++i) {
        const std::uint8_t* framePtr = buf.data() + static_cast<std::size_t>(i) * blockAlign_;
        for (int c = 0; c < info_.channels; ++c) {
            const double s =
                decodeSample(framePtr + static_cast<std::size_t>(c) * bytesPerSample, info_.format) *
                info_.commonAttenuation;
            if (!std::isfinite(s)) {
                throw EngineError(ErrorCode::InvalidPcm, "Non-finite sample on streaming WAV read");
            }
            dest[static_cast<std::size_t>(c)][static_cast<std::size_t>(destOffset + i)] = s;
        }
    }
    return count;
}

WavWriteResult writeWavAtomic(const std::filesystem::path& targetPath, const drum::Channels& pcm,
                              int sampleRate, WavFormat format, bool avoidCollision) {
    if (pcm.size() != 1 && pcm.size() != 2) {
        throw EngineError(ErrorCode::InputInvalid, "WAV writer expects 1 or 2 channels");
    }
    if (sampleRate <= 0 || sampleRate > 768000) {
        throw EngineError(ErrorCode::InputInvalid, "Invalid WAV output sample rate");
    }
    const Frame frames = static_cast<Frame>(pcm[0].size());
    if (frames <= 0) throw EngineError(ErrorCode::InputInvalid, "Cannot write empty WAV");
    for (const auto& ch : pcm) {
        if (static_cast<Frame>(ch.size()) != frames) {
            throw EngineError(ErrorCode::InputInvalid, "Channel length mismatch in WAV writer");
        }
    }
    if (format == WavFormat::Pcm16) {
        // Prefer Float32 or Pcm24 per EX-04; still supported if explicitly passed.
    }

    double peak = 0.0;
    for (const auto& ch : pcm) {
        for (double v : ch) {
            if (!std::isfinite(v)) {
                throw EngineError(ErrorCode::InvalidPcm, "Refusing to write non-finite PCM");
            }
            peak = std::max(peak, std::abs(v));
        }
    }

    const int channels = static_cast<int>(pcm.size());
    const std::uint16_t audioFormat = (format == WavFormat::Float32) ? 3u : 1u;
    const std::uint16_t bitsPerSample =
        (format == WavFormat::Float32) ? 32u : (format == WavFormat::Pcm24 ? 24u : 16u);
    const std::uint16_t blockAlign = static_cast<std::uint16_t>(channels * (bitsPerSample / 8u));
    const std::uint64_t dataBytes64 =
        static_cast<std::uint64_t>(frames) * static_cast<std::uint64_t>(blockAlign);
    if (dataBytes64 + 36u > std::numeric_limits<std::uint32_t>::max()) {
        throw EngineError(ErrorCode::ExportIo, "Output WAV exceeds RIFF 4GB limit");
    }
    const std::uint32_t dataBytes = static_cast<std::uint32_t>(dataBytes64);

    std::error_code ec;
    const auto parent = targetPath.parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, ec);
    if (ec) throw EngineError(ErrorCode::ExportIo, "Cannot create output directory");

    const auto finalPath = avoidCollision ? resolveNonCollidingPath(targetPath) : targetPath;
    std::random_device rd;
    const auto tempName =
        finalPath.wstring() + L".tmp-" + std::to_wstring(rd()) + L"-" + std::to_wstring(rd());
    const std::filesystem::path tempPath = tempName;

    std::uint8_t header[44]{};
    std::memcpy(header + 0, "RIFF", 4);
    writeU32(header + 4, 36u + dataBytes);
    std::memcpy(header + 8, "WAVE", 4);
    std::memcpy(header + 12, "fmt ", 4);
    writeU32(header + 16, 16u);
    writeU16(header + 20, audioFormat);
    writeU16(header + 22, static_cast<std::uint16_t>(channels));
    writeU32(header + 24, static_cast<std::uint32_t>(sampleRate));
    writeU32(header + 28, static_cast<std::uint32_t>(sampleRate) * blockAlign);
    writeU16(header + 32, blockAlign);
    writeU16(header + 34, bitsPerSample);
    std::memcpy(header + 36, "data", 4);
    writeU32(header + 40, dataBytes);

    core::Sha256 hasher;
    try {
        std::ofstream out(tempPath, std::ios::binary | std::ios::trunc);
        if (!out) throw EngineError(ErrorCode::ExportIo, "Cannot create temp WAV file");
        out.write(reinterpret_cast<const char*>(header), 44);
        hasher.update(header, 44);

        std::vector<std::uint8_t> frameBuf(blockAlign);
        for (Frame i = 0; i < frames; ++i) {
            std::size_t off = 0;
            for (int c = 0; c < channels; ++c) {
                const double s = pcm[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)];
                if (format == WavFormat::Float32) {
                    const float f = static_cast<float>(s);
                    std::memcpy(frameBuf.data() + off, &f, 4);
                    off += 4;
                } else if (format == WavFormat::Pcm24) {
                    const double clamped = std::clamp(s, -1.0, 1.0);
                    const std::int32_t q =
                        std::clamp<std::int32_t>(static_cast<std::int32_t>(std::llround(clamped * 8388607.0)),
                                                 -8388608, 8388607);
                    frameBuf[off + 0] = static_cast<std::uint8_t>(q & 0xff);
                    frameBuf[off + 1] = static_cast<std::uint8_t>((q >> 8) & 0xff);
                    frameBuf[off + 2] = static_cast<std::uint8_t>((q >> 16) & 0xff);
                    off += 3;
                } else {
                    const double clamped = std::clamp(s, -1.0, 1.0);
                    const std::int16_t q = static_cast<std::int16_t>(
                        std::clamp<std::int32_t>(static_cast<std::int32_t>(std::llround(clamped * 32767.0)),
                                                 -32768, 32767));
                    writeU16(frameBuf.data() + off, static_cast<std::uint16_t>(q));
                    off += 2;
                }
            }
            out.write(reinterpret_cast<const char*>(frameBuf.data()),
                      static_cast<std::streamsize>(blockAlign));
            hasher.update(frameBuf.data(), blockAlign);
        }
        out.flush();
        if (!out) throw EngineError(ErrorCode::ExportIo, "Failed while writing WAV data");
        out.close();
        if (avoidCollision && std::filesystem::exists(finalPath)) {
            std::filesystem::remove(tempPath, ec);
            throw EngineError(ErrorCode::ExportIo, "Output path appeared during write");
        }
        std::filesystem::rename(tempPath, finalPath, ec);
        if (ec) {
            // If overwriting on Windows, rename fails if dest exists.
            std::filesystem::remove(finalPath, ec);
            ec.clear();
            std::filesystem::rename(tempPath, finalPath, ec);
            if (ec) throw EngineError(ErrorCode::ExportIo, "Atomic rename failed");
        }
    } catch (...) {
        std::error_code rmEc;
        std::filesystem::remove(tempPath, rmEc);
        throw;
    }

    WavWriteResult res;
    res.finalPath = finalPath;
    res.format = format;
    res.sampleRate = sampleRate;
    res.channels = channels;
    res.frames = frames;
    res.peak = peak;
    res.ditherApplied = false;
    res.contentSha256 = core::Sha256::toHex(hasher.finalize());
    return res;
}

WavWriteResult verifyWavFile(const std::filesystem::path& path, int expectedRate,
                             int expectedChannels, Frame expectedFrames) {
    WavSourceReader reader(path, core::Role::Source, {0, -1, true});
    const auto& inf = reader.info();
    if (inf.sourceHz != expectedRate || inf.channels != expectedChannels ||
        inf.totalSourceFrames != expectedFrames) {
        throw EngineError(ErrorCode::ExportIo, "Re-opened WAV metadata mismatch");
    }
    WavWriteResult res;
    res.finalPath = path;
    res.format = inf.format;
    res.sampleRate = inf.sourceHz;
    res.channels = inf.channels;
    res.frames = inf.totalSourceFrames;
    res.peak = inf.originalPeak;
    res.contentSha256 = inf.contentFingerprint;
    return res;
}

} // namespace d2::io
