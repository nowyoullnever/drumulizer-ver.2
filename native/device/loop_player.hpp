#pragma once

#include "device.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace d2::device {

// Real-time zero-alloc, lock-free stereo loop + one-shot preview engine (TIM-05, TIM-06, SES-06).
// Every buffer slot is heap-allocated ONCE at construction (never freed on audio callback).
class LoopPlaybackEngine {
public:
    static constexpr std::size_t kPoolSize = 4;
    static constexpr std::size_t kPreviewPoolSize = 4;
    // Supports up to 32s @ 48kHz (60 BPM 8 bars = 32.0s per TIM-04).
    static constexpr std::size_t kMaxLoopFrames = 48000u * 33u;
    static constexpr std::size_t kMaxPreviewFrames = 48000u * 10u;

    struct LoopSlot {
        std::vector<float> left;
        std::vector<float> right;
        std::size_t frames = 0;
        int sampleRate = 48000;
        std::uint64_t revision = 0;
        bool swapAtBoundary = true;
    };

    struct PreviewSlot {
        std::vector<float> left;
        std::vector<float> right;
        std::size_t frames = 0;
        std::uint64_t generation = 0;
    };

    LoopPlaybackEngine() {
        for (std::size_t i = 0; i < kPoolSize; ++i) {
            loopSlots_[i] = std::make_unique<LoopSlot>();
            loopSlots_[i]->left.resize(kMaxLoopFrames, 0.0f);
            loopSlots_[i]->right.resize(kMaxLoopFrames, 0.0f);
            freeLoops_.push(i);
        }
        for (std::size_t i = 0; i < kPreviewPoolSize; ++i) {
            previewSlots_[i] = std::make_unique<PreviewSlot>();
            previewSlots_[i]->left.resize(kMaxPreviewFrames, 0.0f);
            previewSlots_[i]->right.resize(kMaxPreviewFrames, 0.0f);
            freePreviews_.push(i);
        }
    }

    // Worker/UI thread: reclaim retired buffer indices.
    void reclaim() noexcept {
        std::size_t idx = 0;
        while (retireLoops_.pop(idx)) {
            loopSlots_[idx]->frames = 0;
            freeLoops_.push(idx);
        }
        while (retirePreviews_.pop(idx)) {
            previewSlots_[idx]->frames = 0;
            freePreviews_.push(idx);
        }
    }

    // Worker/UI thread: submit a complete pre-rendered stereo loop buffer.
    bool submitLoop(const float* srcL, const float* srcR, std::size_t frames, int sampleRate,
                    std::uint64_t revision, bool swapAtBoundary) noexcept {
        reclaim();
        if (!srcL || frames == 0 || frames > kMaxLoopFrames) return false;
        std::size_t idx = 0;
        if (!freeLoops_.pop(idx)) return false;

        auto& s = *loopSlots_[idx];
        std::copy_n(srcL, frames, s.left.begin());
        if (srcR) std::copy_n(srcR, frames, s.right.begin());
        else std::copy_n(srcL, frames, s.right.begin());
        s.frames = frames;
        s.sampleRate = sampleRate;
        s.revision = revision;
        s.swapAtBoundary = swapAtBoundary;

        if (!readyLoops_.push(idx)) {
            s.frames = 0;
            freeLoops_.push(idx);
            return false;
        }
        return true;
    }

    // Worker/UI thread: submit an independent one-shot / raw clip preview.
    bool triggerPreview(const float* srcL, const float* srcR, std::size_t frames,
                        std::uint64_t gen = 0) noexcept {
        reclaim();
        if (!srcL || frames == 0) return false;
        const std::size_t n = std::min(frames, kMaxPreviewFrames);
        std::size_t idx = 0;
        if (!freePreviews_.pop(idx)) return false;

        auto& p = *previewSlots_[idx];
        std::copy_n(srcL, n, p.left.begin());
        if (srcR) std::copy_n(srcR, n, p.right.begin());
        else std::copy_n(srcL, n, p.right.begin());
        p.frames = n;
        p.generation = gen;

        if (!readyPreviews_.push(idx)) {
            p.frames = 0;
            freePreviews_.push(idx);
            return false;
        }
        return true;
    }

    void setPlaying(bool play) noexcept { playing_.store(play, std::memory_order_release); }
    bool isPlaying() const noexcept { return playing_.load(std::memory_order_acquire); }

    void setLooping(bool loop) noexcept { looping_.store(loop, std::memory_order_release); }
    bool isLooping() const noexcept { return looping_.load(std::memory_order_acquire); }

    void requestStop() noexcept {
        playing_.store(false, std::memory_order_release);
        resetPlayhead_.store(true, std::memory_order_release);
    }

    void setMasterGain(float gain) noexcept {
        masterGain_.store(std::clamp(gain, 0.0f, 1.5f), std::memory_order_release);
    }
    float masterGain() const noexcept { return masterGain_.load(std::memory_order_acquire); }

    std::size_t playheadFrame() const noexcept { return playheadOut_.load(std::memory_order_acquire); }
    std::size_t totalFrames() const noexcept { return totalFramesOut_.load(std::memory_order_acquire); }
    std::uint64_t activeRevision() const noexcept { return activeRevOut_.load(std::memory_order_acquire); }

    // Audio-thread-only: strictly NO alloc, NO lock, NO IO, NO log, NO UI, NO throw!
    void processBlock(float* outL, float* outR, std::size_t blockFrames) noexcept {
        if (resetPlayhead_.exchange(false, std::memory_order_acq_rel)) {
            playhead_ = 0;
        }

        // Check for newly arrived loop buffer (keep latest, retire skipped ones).
        std::size_t incoming = 0;
        while (readyLoops_.pop(incoming)) {
            if (hasPending_) retireLoops_.push(pendingSlot_);
            pendingSlot_ = incoming;
            hasPending_ = true;
        }

        const bool isPlay = playing_.load(std::memory_order_acquire);
        const bool isLoop = looping_.load(std::memory_order_acquire);
        const float gain = masterGain_.load(std::memory_order_acquire);

        // Apply immediately when stopped, at frame 0, or if swapAtBoundary == false.
        if (hasPending_) {
            const bool immediate = !hasCurrent_ || !isPlay || playhead_ == 0 ||
                                   !loopSlots_[pendingSlot_]->swapAtBoundary;
            if (immediate) {
                if (hasCurrent_) retireLoops_.push(currentSlot_);
                currentSlot_ = pendingSlot_;
                hasCurrent_ = true;
                hasPending_ = false;
                if (playhead_ >= loopSlots_[currentSlot_]->frames) playhead_ = 0;
                totalFramesOut_.store(loopSlots_[currentSlot_]->frames, std::memory_order_release);
                activeRevOut_.store(loopSlots_[currentSlot_]->revision, std::memory_order_release);
            }
        }

        // Check for preview trigger.
        std::size_t pIn = 0;
        while (readyPreviews_.pop(pIn)) {
            if (hasPreview_) retirePreviews_.push(currentPreview_);
            currentPreview_ = pIn;
            hasPreview_ = true;
            previewPos_ = 0;
        }

        for (std::size_t i = 0; i < blockFrames; ++i) {
            float l = 0.0f;
            float r = 0.0f;

            if (isPlay && hasCurrent_) {
                const auto& cur = *loopSlots_[currentSlot_];
                if (playhead_ < cur.frames) {
                    l += cur.left[playhead_];
                    r += cur.right[playhead_];
                    ++playhead_;
                }
                if (playhead_ >= cur.frames) {
                    if (isLoop) {
                        playhead_ = 0;
                        // Seamless boundary swap to pending loop (TIM-06)!
                        if (hasPending_) {
                            retireLoops_.push(currentSlot_);
                            currentSlot_ = pendingSlot_;
                            hasPending_ = false;
                            totalFramesOut_.store(loopSlots_[currentSlot_]->frames,
                                                  std::memory_order_release);
                            activeRevOut_.store(loopSlots_[currentSlot_]->revision,
                                                std::memory_order_release);
                        }
                    } else {
                        playhead_ = 0;
                        playing_.store(false, std::memory_order_release);
                    }
                }
            }

            if (hasPreview_) {
                const auto& pv = *previewSlots_[currentPreview_];
                if (previewPos_ < pv.frames) {
                    l += pv.left[previewPos_];
                    r += pv.right[previewPos_];
                    ++previewPos_;
                }
                if (previewPos_ >= pv.frames) {
                    retirePreviews_.push(currentPreview_);
                    hasPreview_ = false;
                    previewPos_ = 0;
                }
            }

            outL[i] = std::clamp(l * gain, -0.99f, 0.99f);
            outR[i] = std::clamp(r * gain, -0.99f, 0.99f);
        }

        playheadOut_.store(playhead_, std::memory_order_release);
    }

private:
    std::array<std::unique_ptr<LoopSlot>, kPoolSize> loopSlots_;
    SpscQueue<std::size_t, kPoolSize> freeLoops_;
    SpscQueue<std::size_t, kPoolSize> readyLoops_;
    SpscQueue<std::size_t, kPoolSize> retireLoops_;
    std::size_t currentSlot_ = 0;
    std::size_t pendingSlot_ = 0;
    bool hasCurrent_ = false;
    bool hasPending_ = false;
    std::size_t playhead_ = 0;

    std::array<std::unique_ptr<PreviewSlot>, kPreviewPoolSize> previewSlots_;
    SpscQueue<std::size_t, kPreviewPoolSize> freePreviews_;
    SpscQueue<std::size_t, kPreviewPoolSize> readyPreviews_;
    SpscQueue<std::size_t, kPreviewPoolSize> retirePreviews_;
    std::size_t currentPreview_ = 0;
    bool hasPreview_ = false;
    std::size_t previewPos_ = 0;

    std::atomic<bool> playing_{false};
    std::atomic<bool> looping_{true};
    std::atomic<bool> resetPlayhead_{false};
    std::atomic<float> masterGain_{0.85f};
    std::atomic<std::size_t> playheadOut_{0};
    std::atomic<std::size_t> totalFramesOut_{0};
    std::atomic<std::uint64_t> activeRevOut_{0};
};

} // namespace d2::device
