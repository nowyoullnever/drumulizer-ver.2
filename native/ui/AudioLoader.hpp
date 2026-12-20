#pragma once

#include "core.hpp"
#include "wav.hpp"

#include <filesystem>
#include <memory>
#include <string>

namespace d2::ui {

struct LoadedAudio {
    std::shared_ptr<io::SourceReader> reader;
    std::string displayName;
    std::string formatLabel;
    core::Frame totalFrames = 0;
    core::Frame selectedFirstFrame = 0;
    core::Frame selectedEndFrame = 0;
    int sourceHz = 48000;
    int channels = 2;
};

// Unified offline decoder supporting WAV (streaming WavSourceReader), MP3, and FLAC (JUCE AudioFormatManager).
// Handles Unicode/Korean paths and validates duration bounds for SOURCE (50ms..600s) / TARGET (100ms..30s).
LoadedAudio loadAudioFile(const std::filesystem::path& path, core::Role role,
                          core::Frame firstFrame = 0, core::Frame endFrame = -1,
                          core::CancelToken* cancel = nullptr);

// Inspect duration/format without loading full PCM into RAM (for trim-range prompt).
bool inspectAudioMetadata(const std::filesystem::path& path, int& outHz, int& outChannels,
                          core::Frame& outTotalFrames, std::string& outFormatLabel,
                          std::string& outError);

// Build resolution-independent min/max peak overview WITHOUT holding full source PCM in RAM.
// Safe to call from a background worker thread; checks cancel token between chunks.
struct PeakOverview {
    std::vector<float> mins;
    std::vector<float> maxs;
    core::Frame totalFrames = 0;
    int sampleRate = 48000;
    int bins = 0;
};
PeakOverview buildFilePeakOverview(const std::filesystem::path& path, int bins = 1024,
                                   core::CancelToken* cancel = nullptr);

// Read a short preview window [firstFrame, endFrame) directly from disk for Range Editor preview.
drum::Channels readPreviewSlice(const std::filesystem::path& path, core::Frame firstFrame,
                                core::Frame endFrame, int& outSampleRate,
                                core::CancelToken* cancel = nullptr);

} // namespace d2::ui
