#pragma once

#include "core.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace d2::io {

enum class WavFormat { Pcm16, Pcm24, Float32 };

struct SourceInfo {
    std::string contentFingerprint;
    core::Role role = core::Role::Source;
    int sourceHz = 0;
    int engineHz = 0;
    int channels = 0;
    core::Frame totalSourceFrames = 0;
    core::Frame firstSourceFrame = 0;
    core::Frame endSourceFrame = 0;
    core::Frame engineFrames = 0;
    WavFormat format = WavFormat::Float32;
    double commonAttenuation = 1.0; // <= 1.0 if peak > 1.0 attenuation was requested
    double originalPeak = 0.0;
    core::Frame decodedOrigin = 0; // file coordinate of frame zero for a pre-decoded slice
};

struct ReadOptions {
    core::Frame firstFrame = 0;
    core::Frame endFrame = -1; // -1 means full file
    bool allowCommonAttenuation = false;
};

// Abstract reader interface shared by MemorySourceReader and WavSourceReader (AR-02).
class SourceReader {
public:
    virtual ~SourceReader() = default;
    virtual const SourceInfo& info() const noexcept = 0;
    // Reads exactly count frames starting at pos (relative to selected range, internal rate)
    // into dest[ch][offset .. offset+count-1]. Returns actual frames read.
    virtual core::Frame read(core::Frame pos, core::Frame count, drum::Channels& dest,
                             int destOffset) const = 0;
};

class MemorySourceReader final : public SourceReader {
public:
  MemorySourceReader(drum::Channels pcm, int sourceHz, core::Role role, std::string fingerprint = {},
                     const ReadOptions &opts = {}, core::Frame decodedOrigin = 0);
  const SourceInfo &info() const noexcept override { return info_; }
  core::Frame read(core::Frame pos, core::Frame count, drum::Channels &dest,
                   int destOffset) const override;

private:
    SourceInfo info_;
    drum::Channels pcm_;
};

// Reads local WAV (PCM16, PCM24, IEEE float32; mono/stereo). Supports UTF-8/Korean paths.
class WavSourceReader final : public SourceReader {
public:
    WavSourceReader(const std::filesystem::path& path, core::Role role,
                    const ReadOptions& opts = {}, core::CancelToken* cancel = nullptr);
    const SourceInfo& info() const noexcept override { return info_; }
    core::Frame read(core::Frame pos, core::Frame count, drum::Channels& dest,
                     int destOffset) const override;
    static SourceInfo inspectHeader(const std::filesystem::path& path, core::Role role);

private:
    SourceInfo info_;
    drum::Channels pcm_; // populated only when resampling non-44.1/48kHz sources
    std::filesystem::path path_;
    std::uint64_t dataOffset_ = 0;
    std::uint16_t blockAlign_ = 0;
    std::uint16_t bitsPerSample_ = 0;
    bool streaming_ = false;
    std::filesystem::file_time_type lastWrite_{};
    void verifyFileStamp() const;
};

struct WavWriteResult {
    std::filesystem::path finalPath;
    WavFormat format = WavFormat::Float32;
    int sampleRate = 48000;
    int channels = 1;
    core::Frame frames = 0;
    double peak = 0.0;
    bool ditherApplied = false;
    std::string contentSha256;
};

// Windowed-sinc resampler with filter-delay compensation (IN-04).
drum::Channels resampleWindowedSinc(const drum::Channels& input, int sourceHz, int targetHz);

// Atomic WAV writer (temp file on same volume -> rename, suffix on collision) (EX-04, EX-05).
WavWriteResult writeWavAtomic(const std::filesystem::path& targetPath, const drum::Channels& pcm,
                              int sampleRate, WavFormat format = WavFormat::Float32,
                              bool avoidCollision = true);

// Re-reads a saved WAV and verifies header + finite PCM + peak + exact frames (EX-04).
WavWriteResult verifyWavFile(const std::filesystem::path& path, int expectedRate,
                             int expectedChannels, core::Frame expectedFrames);

} // namespace d2::io
